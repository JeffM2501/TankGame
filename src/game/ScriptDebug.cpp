#include "game/ScriptDebug.h"

#include "core/Log.h"
#include "core/Version.h"
#include "game/RoomManager.h"
#include "script/Runtime.h"

namespace tg::game {

namespace {

using Json = nlohmann::json;

Json pins(const std::vector<script::DebugSession::Pin>& list)
{
    Json out = Json::array();
    for (const auto& p : list)
        out.push_back(Json::array({p.pin, p.value}));
    return out;
}

std::optional<script::DebugSession::Command> parseCommand(const std::string& text)
{
    using C = script::DebugSession::Command;
    if (text == "continue")
        return C::Continue;
    if (text == "step")
        return C::Step;
    if (text == "step_over")
        return C::StepOver;
    if (text == "pause")
        return C::Pause;
    return std::nullopt;
}

} // namespace

ScriptDebugService::ScriptDebugService(RoomManager& rooms, std::filesystem::path dataDir)
    : m_rooms(rooms), m_scriptsDir(std::move(dataDir) / "scripts")
{
}

ScriptDebugService::~ScriptDebugService()
{
    for (auto& [id, client] : m_clients)
        detach(id, client, {}, false);
}

std::string ScriptDebugService::keyOf(const script::Program& program) const
{
    if (program.source.empty())
        return program.name;
    std::error_code ec;
    const auto file = std::filesystem::weakly_canonical(program.source, ec);
    const auto dir = std::filesystem::weakly_canonical(m_scriptsDir, ec);
    const auto relative = std::filesystem::relative(file, dir, ec);
    if (!ec && !relative.empty() && relative.native()[0] != '.' && !relative.is_absolute()) {
        std::filesystem::path name = relative;
        return name.replace_extension().generic_string();
    }
    return file.generic_string();
}

void ScriptDebugService::send(std::uint32_t client, Json message)
{
    m_outgoing.emplace_back(client, std::move(message));
}

void ScriptDebugService::connect(std::uint32_t client)
{
    m_clients[client];
}

void ScriptDebugService::disconnect(std::uint32_t client)
{
    const auto it = m_clients.find(client);
    if (it == m_clients.end())
        return;
    detach(client, it->second, {}, false);
    m_clients.erase(it);
}

Json ScriptDebugService::scriptsOf(const script::Runtime& runtime) const
{
    Json scripts = Json::array();
    for (std::size_t i = 0; i < runtime.layers(); ++i) {
        const script::Program& p = runtime.program(i);
        scripts.push_back({{"key", keyOf(p)}, {"name", p.name}, {"file", p.source.generic_string()}});
    }
    return scripts;
}

Json ScriptDebugService::roomList() const
{
    Json rooms = Json::array();
    for (std::size_t i = 0; i < m_rooms.roomCount(); ++i) {
        const HostedRoom& r = m_rooms.room(i);
        Json keys = Json::array();
        if (const script::Runtime* rt = r.room().world().scriptRuntime())
            for (std::size_t l = 0; l < rt->layers(); ++l)
                keys.push_back(keyOf(rt->program(l)));
        rooms.push_back({{"name", r.name()}, {"map", r.config().mapName}, {"scripts", std::move(keys)}});
    }
    return {{"type", "rooms"}, {"rooms", std::move(rooms)}};
}

void ScriptDebugService::handle(std::uint32_t id, const Json& message)
{
    const auto it = m_clients.find(id);
    if (it == m_clients.end() || !message.is_object() || !message.contains("type") || !message["type"].is_string())
        return;
    Client& client = it->second;
    const std::string type = message["type"].get<std::string>();
    try {
        if (type == "hello") {
            const int version = message.value("version", 0);
            if (version != kScriptDebugVersion) {
                send(id, {{"type", "error"},
                          {"text", "this server speaks debug protocol " + std::to_string(kScriptDebugVersion) +
                                       ", the editor " + std::to_string(version) + ": use the same build"}});
                return;
            }
            send(id, {{"type", "hello"},
                      {"version", kScriptDebugVersion},
                      {"server", std::string(kGameName) + " " + kVersionString}});
        } else if (type == "rooms") {
            send(id, roomList());
        } else if (type == "attach") {
            attach(id, client, message.value("room", std::string()));
        } else if (type == "detach") {
            detach(id, client, "detached", true);
        } else if (type == "breakpoints") {
            if (!client.session)
                return;
            std::set<std::string> nodes;
            for (const Json& n : message.value("nodes", Json::array()))
                if (n.is_string())
                    nodes.insert(n.get<std::string>());
            client.session->setBreakpoints(message.value("script", std::string()), std::move(nodes));
        } else if (type == "trace") {
            if (client.session)
                client.session->setTracing(message.value("on", true));
        } else if (type == "command") {
            const auto command = parseCommand(message.value("command", std::string()));
            if (!command) {
                send(id, {{"type", "error"}, {"text", "unknown command"}});
                return;
            }
            if (client.session)
                client.session->command(*command);
        } else {
            send(id, {{"type", "error"}, {"text", "unknown message '" + type + "'"}});
        }
    } catch (const Json::exception& e) {
        send(id, {{"type", "error"}, {"text", std::string("bad message: ") + e.what()}});
    }
}

void ScriptDebugService::attach(std::uint32_t id, Client& client, const std::string& room)
{
    if (!client.room.empty())
        detach(id, client, {}, false);
    HostedRoom* r = m_rooms.findRoom(room);
    if (!r) {
        send(id, {{"type", "error"}, {"text", "no room '" + room + "'"}});
        return;
    }
    for (const auto& [otherId, other] : m_clients)
        if (otherId != id && other.room == room) {
            send(id, {{"type", "error"}, {"text", "another editor is debugging '" + room + "'"}});
            return;
        }
    client.room = room;
    // Values become text through the room's runtime (which names tanks and teams).
    client.session = std::make_shared<script::DebugSession>(
        [c = &client](script::ValueType type, const script::Value& value) {
            return c->runtime ? c->runtime->format(type, value) : std::string();
        });
    client.runtime = nullptr;
    client.stopsSent = 0;
    client.pausedSent = false;
    TG_INFO("script debugging: an editor attached to room '{}'", room);
    follow(id, client, 0.0);
}

void ScriptDebugService::detach(std::uint32_t id, Client& client, const std::string& reason, bool tell)
{
    if (client.room.empty())
        return;
    if (HostedRoom* r = m_rooms.findRoom(client.room))
        if (script::Runtime* rt = r->room().scriptRuntime(); rt && rt == client.runtime)
            rt->setDebugger(nullptr); // a paused room carries on at its next tick
    TG_INFO("script debugging: the editor left room '{}'", client.room);
    client.room.clear();
    client.session.reset();
    client.runtime = nullptr;
    if (tell)
        send(id, {{"type", "detached"}, {"reason", reason}});
}

void ScriptDebugService::follow(std::uint32_t id, Client& client, double now)
{
    HostedRoom* r = m_rooms.findRoom(client.room);
    if (!r) {
        client.runtime = nullptr; // went with the room
        detach(id, client, "the room closed", true);
        return;
    }
    script::Runtime* rt = r->room().scriptRuntime();
    if (rt != client.runtime) { // attached, or the room was rebuilt (its map saved)
        client.runtime = rt;
        if (rt) {
            rt->setDebugger(client.session.get());
            std::vector<std::string> keys;
            for (std::size_t l = 0; l < rt->layers(); ++l)
                keys.push_back(keyOf(rt->program(l)));
            client.session->setLayers(std::move(keys));
        }
        client.pausedSent = false;
        send(id, {{"type", "attached"},
                  {"room", client.room},
                  {"scripts", rt ? scriptsOf(*rt) : Json::array()}});
    }
    if (!rt)
        return;
    script::DebugSession& s = *client.session;
    for (std::string& note : s.takeNotes())
        send(id, {{"type", "note"}, {"text", std::move(note)}});
    if (s.tracing() && now - client.lastTrace >= traceInterval) {
        client.lastTrace = now;
        script::DebugSession::Trace t = s.takeTrace();
        if (!t.nodes.empty() || t.dropped) {
            const auto& keys = s.layers();
            Json nodes = Json::array();
            for (const auto& n : t.nodes)
                nodes.push_back({{"script", n.layer < keys.size() ? keys[n.layer] : std::string()},
                                 {"node", n.node},
                                 {"count", n.count},
                                 {"in", pins(n.inputs)},
                                 {"out", pins(n.outputs)}});
            send(id, {{"type", "trace"}, {"nodes", std::move(nodes)}, {"dropped", t.dropped}});
        }
    }
    const auto& stop = s.stop();
    if (stop && s.stopCount() != client.stopsSent) {
        client.stopsSent = s.stopCount();
        client.pausedSent = true;
        const auto& keys = s.layers();
        send(id, {{"type", "paused"},
                  {"script", stop->layer < keys.size() ? keys[stop->layer] : std::string()},
                  {"node", stop->node},
                  {"event", stop->what},
                  {"breakpoint", stop->breakpoint},
                  {"in", pins(stop->inputs)}});
    } else if (!stop && client.pausedSent) {
        client.pausedSent = false;
        send(id, {{"type", "resumed"}});
    }
}

void ScriptDebugService::update(double now)
{
    for (auto& [id, client] : m_clients)
        if (!client.room.empty())
            follow(id, client, now);
}

// ---------------------------------------------------------------------------

ScriptDebugServer::ScriptDebugServer(RoomManager& rooms, std::filesystem::path dataDir)
    : m_service(rooms, std::move(dataDir))
{
}

bool ScriptDebugServer::listen(std::uint16_t port, const net::ServerIdentity& identity)
{
    m_transport.setIdentity(identity);
    return m_transport.listen(port, 8, 8);
}

void ScriptDebugServer::poll(double now)
{
    m_events.clear();
    m_transport.poll(m_events, 0);
    for (net::TransportEvent& ev : m_events) {
        switch (ev.type) {
        case net::TransportEvent::Type::Connected: m_service.connect(ev.peerId); break;
        case net::TransportEvent::Type::Disconnected: m_service.disconnect(ev.peerId); break;
        case net::TransportEvent::Type::Packet: {
            const auto message =
                nlohmann::json::parse(std::string(ev.bytes.begin(), ev.bytes.end()), nullptr, false);
            if (!message.is_discarded())
                m_service.handle(ev.peerId, message);
            break;
        }
        }
    }
    m_service.update(now);
    for (auto& [client, message] : m_service.takeOutgoing()) {
        const std::string text = message.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        m_transport.send(client, std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()), true);
    }
}

} // namespace tg::game
