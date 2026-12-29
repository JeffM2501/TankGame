#include "game/ScriptDebug.h"

#include "core/Log.h"
#include "core/Version.h"
#include "game/RoomManager.h"
#include "script/Runtime.h"

namespace tg::game
{

namespace
{

using Json = nlohmann::json;

Json Pins(const std::vector<script::DebugSession::Pin>& list)
{
    Json out = Json::array();
    for (const auto& p : list)
    {
        out.push_back(Json::array({p.pin, p.value}));
    }
    return out;
}

// Adds where a node in a function is.
void AddPlace(Json& to, const script::DebugSession::Place& place)
{
    if (place.function.empty())
    {
        return;
    }
    Json calls = Json::array();
    for (const auto& [function, node] : place.calls)
    {
        calls.push_back(Json::array({function, node}));
    }
    to["place"] = {{"function", place.function}, {"id", place.id}, {"calls", std::move(calls)}};
    if (!place.import.empty())
    {
        to["place"]["import"] = place.import;
        to["place"]["ownCalls"] = place.ownCalls;
    }
}

std::optional<script::DebugSession::Command> ParseCommand(const std::string& text)
{
    using C = script::DebugSession::Command;
    if (text == "continue")
    {
        return C::CONTINUE;
    }
    if (text == "step")
    {
        return C::STEP;
    }
    if (text == "step_over")
    {
        return C::STEP_OVER;
    }
    if (text == "pause")
    {
        return C::PAUSE;
    }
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
    {
        Detach(id, client, {}, false);
    }
}

std::string ScriptDebugService::KeyOf(const script::Program& program) const
{
    if (program.source.empty())
    {
        return program.name;
    }
    std::error_code ec;
    const auto file = std::filesystem::weakly_canonical(program.source, ec);
    const auto dir = std::filesystem::weakly_canonical(m_scriptsDir, ec);
    const auto relative = std::filesystem::relative(file, dir, ec);
    if (!ec && !relative.empty() && relative.native()[0] != '.' && !relative.is_absolute())
    {
        std::filesystem::path name = relative;
        return name.replace_extension().generic_string();
    }
    return file.generic_string();
}

void ScriptDebugService::Send(std::uint32_t client, Json message)
{
    m_outgoing.emplace_back(client, std::move(message));
}

void ScriptDebugService::Connect(std::uint32_t client)
{
    m_clients[client];
}

void ScriptDebugService::Disconnect(std::uint32_t client)
{
    const auto it = m_clients.find(client);
    if (it == m_clients.end())
    {
        return;
    }
    Detach(client, it->second, {}, false);
    m_clients.erase(it);
}

Json ScriptDebugService::ScriptsOf(const script::Runtime& runtime) const
{
    Json scripts = Json::array();
    for (std::size_t i = 0; i < runtime.Layers(); ++i)
    {
        const script::Program& p = runtime.GetProgram(i);
        scripts.push_back({{"key", KeyOf(p)}, {"name", p.name}, {"file", p.source.generic_string()}});
    }
    return scripts;
}

Json ScriptDebugService::GetRoomList() const
{
    Json rooms = Json::array();
    for (std::size_t i = 0; i < m_rooms.RoomCount(); ++i)
    {
        const HostedRoom& r = m_rooms.GetRoom(i);
        Json keys = Json::array();
        if (const script::Runtime* rt = r.GetRoom().GetWorld().ScriptRuntime())
        {
            for (std::size_t l = 0; l < rt->Layers(); ++l)
            {
                keys.push_back(KeyOf(rt->GetProgram(l)));
            }
        }
        rooms.push_back({{"name", r.Name()}, {"map", r.GetConfig().mapName}, {"scripts", std::move(keys)}});
    }
    return {{"type", "rooms"}, {"rooms", std::move(rooms)}};
}

void ScriptDebugService::Handle(std::uint32_t id, const Json& message)
{
    const auto it = m_clients.find(id);
    if (it == m_clients.end() || !message.is_object() || !message.contains("type") || !message["type"].is_string())
    {
        return;
    }
    Client& client = it->second;
    const std::string type = message["type"].get<std::string>();
    try
    {
        if (type == "hello")
        {
            const int version = message.value("version", 0);
            if (version != SCRIPT_DEBUG_VERSION)
            {
                Send(id, {{"type", "error"},
                          {"text", "this server speaks debug protocol " + std::to_string(SCRIPT_DEBUG_VERSION) +
                                       ", the editor " + std::to_string(version) + ": use the same build"}});
                return;
            }
            Send(id, {{"type", "hello"},
                      {"version", SCRIPT_DEBUG_VERSION},
                      {"server", std::string(GAME_NAME) + " " + VERSION_STRING}});
        }
        else if (type == "rooms")
        {
            Send(id, GetRoomList());
        }
        else if (type == "attach")
        {
            Attach(id, client, message.value("room", std::string()));
        }
        else if (type == "detach")
        {
            Detach(id, client, "detached", true);
        }
        else if (type == "breakpoints")
        {
            if (!client.session)
            {
                return;
            }
            std::set<std::string> nodes;
            for (const Json& n : message.value("nodes", Json::array()))
            {
                if (n.is_string())
                {
                    nodes.insert(n.get<std::string>());
                }
            }
            client.session->SetBreakpoints(message.value("script", std::string()), std::move(nodes));
        }
        else if (type == "trace")
        {
            if (client.session)
            {
                client.session->SetTracing(message.value("on", true));
            }
        }
        else if (type == "command")
        {
            const auto command = ParseCommand(message.value("command", std::string()));
            if (!command)
            {
                Send(id, {{"type", "error"}, {"text", "unknown command"}});
                return;
            }
            if (client.session)
            {
                client.session->RunCommand(*command);
            }
        }
        else
        {
            Send(id, {{"type", "error"}, {"text", "unknown message '" + type + "'"}});
        }
    }
    catch (const Json::exception& e)
    {
        Send(id, {{"type", "error"}, {"text", std::string("bad message: ") + e.what()}});
    }
}

void ScriptDebugService::Attach(std::uint32_t id, Client& client, const std::string& room)
{
    if (!client.room.empty())
    {
        Detach(id, client, {}, false);
    }
    HostedRoom* r = m_rooms.FindRoom(room);
    if (!r)
    {
        Send(id, {{"type", "error"}, {"text", "no room '" + room + "'"}});
        return;
    }
    for (const auto& [otherId, other] : m_clients)
    {
        if (otherId != id && other.room == room)
        {
            Send(id, {{"type", "error"}, {"text", "another editor is debugging '" + room + "'"}});
            return;
        }
    }
    client.room = room;
    // Values become text through the room's runtime (which names tanks and teams).
    client.session = std::make_shared<script::DebugSession>(
        [c = &client](script::ValueType type, const script::Value& value)
        {
            return c->runtime ? c->runtime->Format(type, value) : std::string();
        });
    client.runtime = nullptr;
    client.stopsSent = 0;
    client.pausedSent = false;
    TG_INFO("script debugging: an editor attached to room '{}'", room);
    Follow(id, client, 0.0);
}

void ScriptDebugService::Detach(std::uint32_t id, Client& client, const std::string& reason, bool tell)
{
    if (client.room.empty())
    {
        return;
    }
    if (HostedRoom* r = m_rooms.FindRoom(client.room))
    {
        if (script::Runtime* rt = r->GetRoom().ScriptRuntime(); rt && rt == client.runtime)
        {
            rt->SetDebugger(nullptr); // a paused room carries on at its next tick
        }
    }
    TG_INFO("script debugging: the editor left room '{}'", client.room);
    client.room.clear();
    client.session.reset();
    client.runtime = nullptr;
    if (tell)
    {
        Send(id, {{"type", "detached"}, {"reason", reason}});
    }
}

void ScriptDebugService::Follow(std::uint32_t id, Client& client, double now)
{
    HostedRoom* r = m_rooms.FindRoom(client.room);
    if (!r)
    {
        client.runtime = nullptr; // went with the room
        Detach(id, client, "the room closed", true);
        return;
    }
    script::Runtime* rt = r->GetRoom().ScriptRuntime();
    if (rt != client.runtime)
    { // attached, or the room was rebuilt (its map saved)
        client.runtime = rt;
        if (rt)
        {
            rt->SetDebugger(client.session.get());
            std::vector<std::string> keys;
            for (std::size_t l = 0; l < rt->Layers(); ++l)
            {
                keys.push_back(KeyOf(rt->GetProgram(l)));
            }
            client.session->SetLayers(std::move(keys));
        }
        client.pausedSent = false;
        Send(id, {{"type", "attached"}, {"room", client.room}, {"scripts", rt ? ScriptsOf(*rt) : Json::array()}});
    }
    if (!rt)
    {
        return;
    }
    script::DebugSession& s = *client.session;
    for (std::string& note : s.TakeNotes())
    {
        Send(id, {{"type", "note"}, {"text", std::move(note)}});
    }
    if (s.Tracing() && now - client.lastTrace >= traceInterval)
    {
        client.lastTrace = now;
        script::DebugSession::Trace t = s.TakeTrace();
        if (!t.nodes.empty() || t.dropped)
        {
            const auto& keys = s.Layers();
            Json nodes = Json::array();
            for (const auto& n : t.nodes)
            {
                nodes.push_back({{"script", n.layer < keys.size() ? keys[n.layer] : std::string()},
                                 {"node", n.node},
                                 {"count", n.count},
                                 {"in", Pins(n.inputs)},
                                 {"out", Pins(n.outputs)}});
                AddPlace(nodes.back(), n.place);
            }
            Send(id, {{"type", "trace"}, {"nodes", std::move(nodes)}, {"dropped", t.dropped}});
        }
    }
    const auto& stop = s.GetStop();
    if (stop && s.StopCount() != client.stopsSent)
    {
        client.stopsSent = s.StopCount();
        client.pausedSent = true;
        const auto& keys = s.Layers();
        Json paused{{"type", "paused"},
                    {"script", stop->layer < keys.size() ? keys[stop->layer] : std::string()},
                    {"node", stop->node},
                    {"event", stop->what},
                    {"breakpoint", stop->breakpoint},
                    {"in", Pins(stop->inputs)}};
        AddPlace(paused, stop->place);
        Send(id, std::move(paused));
    }
    else if (!stop && client.pausedSent)
    {
        client.pausedSent = false;
        Send(id, {{"type", "resumed"}});
    }
}

void ScriptDebugService::Update(double now)
{
    for (auto& [id, client] : m_clients)
    {
        if (!client.room.empty())
        {
            Follow(id, client, now);
        }
    }
}

// ---------------------------------------------------------------------------

ScriptDebugServer::ScriptDebugServer(RoomManager& rooms, std::filesystem::path dataDir)
    : m_service(rooms, std::move(dataDir))
{
}

bool ScriptDebugServer::Listen(std::uint16_t port, const net::ServerIdentity& identity)
{
    m_transport.SetIdentity(identity);
    return m_transport.Listen(port, 8, 8);
}

void ScriptDebugServer::Poll(double now)
{
    m_events.clear();
    m_transport.Poll(m_events, 0);
    for (net::TransportEvent& ev : m_events)
    {
        switch (ev.type)
        {
        case net::TransportEvent::Type::CONNECTED:
            m_service.Connect(ev.peerId);
            break;
        case net::TransportEvent::Type::DISCONNECTED:
            m_service.Disconnect(ev.peerId);
            break;
        case net::TransportEvent::Type::PACKET:
        {
            const auto message = nlohmann::json::parse(std::string(ev.bytes.begin(), ev.bytes.end()), nullptr, false);
            if (!message.is_discarded())
            {
                m_service.Handle(ev.peerId, message);
            }
            break;
        }
        }
    }
    m_service.Update(now);
    for (auto& [client, message] : m_service.TakeOutgoing())
    {
        const std::string text = message.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        m_transport.Send(client, std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()), true);
    }
}

} // namespace tg::game
