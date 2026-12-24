#include "editor/ScriptDebugClient.h"

#include "script/Debugger.h"

#include <charconv>

namespace tg::editor {

using Json = nlohmann::json;

ScriptDebugClient::ScriptDebugClient() = default;

ScriptDebugClient::~ScriptDebugClient()
{
    disconnect();
}

bool ScriptDebugClient::connect(const std::string& address, std::uint16_t defaultPort, std::string* error)
{
    disconnect();
    std::string host = address;
    std::uint16_t port = defaultPort;
    if (const auto colon = address.rfind(':'); colon != std::string::npos) {
        host = address.substr(0, colon);
        const std::string digits = address.substr(colon + 1);
        const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), port);
        if (ec != std::errc{} || ptr != digits.data() + digits.size() || port == 0) {
            *error = "'" + digits + "' is not a port";
            return false;
        }
    }
    if (host.empty())
        host = "127.0.0.1";
    if (!m_enet.ok()) {
        *error = "the network library didn't start";
        return false;
    }
    m_transport = std::make_unique<net::EnetClientTransport>();
    if (!m_transport->connect(host, port)) {
        m_transport.reset();
        *error = "can't reach " + host;
        return false;
    }
    m_address = host + ":" + std::to_string(port);
    m_state = State::Connecting;
    m_startedAt = m_now;
    return true;
}

void ScriptDebugClient::disconnect()
{
    if (m_transport) {
        if (m_state == State::Attached)
            send({{"type", "detach"}});
        m_transport->disconnect();
        m_transport.reset();
        line(false, "debugger: disconnected from " + m_address);
    }
    m_state = State::Idle;
    m_rooms.clear();
    m_room.clear();
    m_scripts.clear();
    m_trace.clear();
    m_stop.reset();
}

void ScriptDebugClient::send(const Json& message)
{
    if (!m_transport)
        return;
    const std::string text = message.dump();
    m_transport->send(std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()), true);
}

void ScriptDebugClient::attach(const std::string& room)
{
    m_wantRoom = room;
    if (m_state == State::Connected || m_state == State::Attached)
        send({{"type", "attach"}, {"room", room}});
}

void ScriptDebugClient::detach()
{
    m_wantRoom.clear();
    if (m_state == State::Attached)
        send({{"type", "detach"}});
}

void ScriptDebugClient::refreshRooms()
{
    if (m_state == State::Connected || m_state == State::Attached)
        send({{"type", "rooms"}});
}

void ScriptDebugClient::setTracing(bool on)
{
    m_tracing = on;
    if (m_state == State::Attached)
        send({{"type", "trace"}, {"on", on}});
}

void ScriptDebugClient::command(const char* command)
{
    if (m_state == State::Attached)
        send({{"type", "command"}, {"command", command}});
}

void ScriptDebugClient::update(double now)
{
    m_now = now;
    if (!m_transport)
        return;
    m_events.clear();
    m_transport->poll(m_events, 0);
    for (net::TransportEvent& ev : m_events) {
        switch (ev.type) {
        case net::TransportEvent::Type::Connected:
            send({{"type", "hello"}, {"version", script::kScriptDebugVersion}});
            break;
        case net::TransportEvent::Type::Disconnected: {
            const std::string why = ev.reason.empty() ? std::string("the connection closed") : ev.reason;
            const bool wasUp = m_state != State::Connecting;
            m_transport.reset();
            line(true, "debugger: " + (wasUp ? why : "no debug server at " + m_address + " (" + why + ")"));
            disconnect();
            return;
        }
        case net::TransportEvent::Type::Packet: {
            const Json message = Json::parse(std::string(ev.bytes.begin(), ev.bytes.end()), nullptr, false);
            if (message.is_object())
                receive(message, now);
            break;
        }
        }
        if (!m_transport)
            return;
    }
}

std::vector<ScriptDebugClient::Pin> ScriptDebugClient::pins(const Json& list)
{
    std::vector<Pin> out;
    if (list.is_array())
        for (const Json& p : list)
            if (p.is_array() && p.size() == 2 && p[0].is_string() && p[1].is_string())
                out.push_back({p[0].get<std::string>(), p[1].get<std::string>()});
    return out;
}

void ScriptDebugClient::receive(const Json& m, double now)
{
    const std::string type = m.value("type", std::string());
    if (type == "hello") {
        m_state = State::Connected;
        m_server = m.value("server", std::string());
        line(false, "debugger: connected to " + m_address + " (" + m_server + ")");
        send({{"type", "rooms"}});
        if (!m_wantRoom.empty())
            send({{"type", "attach"}, {"room", m_wantRoom}});
    } else if (type == "rooms") {
        m_rooms.clear();
        for (const Json& r : m.value("rooms", Json::array())) {
            Room room;
            room.name = r.value("name", std::string());
            room.map = r.value("map", std::string());
            for (const Json& s : r.value("scripts", Json::array()))
                if (s.is_string())
                    room.scripts.push_back(s.get<std::string>());
            m_rooms.push_back(std::move(room));
        }
    } else if (type == "attached") {
        const std::string room = m.value("room", std::string());
        if (m_state != State::Attached || room != m_room)
            line(false, "debugger: attached to room '" + room + "'");
        m_state = State::Attached;
        m_room = room;
        m_scripts.clear();
        for (const Json& s : m.value("scripts", Json::array()))
            m_scripts.push_back(
                {s.value("key", std::string()), s.value("name", std::string()), s.value("file", std::string())});
        m_trace.clear();
        m_stop.reset();
        send({{"type", "trace"}, {"on", m_tracing}});
        for (const auto& [script, nodes] : m_breakpoints)
            sendBreakpoints(script);
    } else if (type == "detached") {
        line(false, "debugger: left room '" + m_room + "' (" + m.value("reason", std::string()) + ")");
        m_state = State::Connected;
        m_room.clear();
        m_scripts.clear();
        m_trace.clear();
        m_stop.reset();
    } else if (type == "trace") {
        for (const Json& n : m.value("nodes", Json::array())) {
            NodeRun& run = m_trace[n.value("script", std::string())][n.value("node", std::string())];
            run.count += n.value("count", 0u);
            run.lastSeen = now;
            run.inputs = pins(n.value("in", Json::array()));
            run.outputs = pins(n.value("out", Json::array()));
        }
    } else if (type == "paused") {
        Stop s;
        s.script = m.value("script", std::string());
        s.node = m.value("node", std::string());
        s.event = m.value("event", std::string());
        s.breakpoint = m.value("breakpoint", false);
        s.inputs = pins(m.value("in", Json::array()));
        m_stop = std::move(s);
        m_newStop = true;
    } else if (type == "resumed") {
        m_stop.reset();
    } else if (type == "note") {
        line(false, "debugger: " + m.value("text", std::string()));
    } else if (type == "error") {
        line(true, "debugger: " + m.value("text", std::string()));
    }
}

const ScriptDebugClient::Script* ScriptDebugClient::script(const std::string& key) const
{
    for (const Script& s : m_scripts)
        if (s.key == key)
            return &s;
    return nullptr;
}

const std::map<std::string, ScriptDebugClient::NodeRun>& ScriptDebugClient::trace(const std::string& script) const
{
    static const std::map<std::string, NodeRun> kNone;
    const auto it = m_trace.find(script);
    return it == m_trace.end() ? kNone : it->second;
}

bool ScriptDebugClient::hasBreakpoint(const std::string& script, const std::string& node) const
{
    const auto it = m_breakpoints.find(script);
    return it != m_breakpoints.end() && it->second.contains(node);
}

const std::set<std::string>& ScriptDebugClient::breakpoints(const std::string& script) const
{
    static const std::set<std::string> kNone;
    const auto it = m_breakpoints.find(script);
    return it == m_breakpoints.end() ? kNone : it->second;
}

void ScriptDebugClient::toggleBreakpoint(const std::string& script, const std::string& node)
{
    auto& nodes = m_breakpoints[script];
    if (!nodes.erase(node))
        nodes.insert(node);
    sendBreakpoints(script);
}

void ScriptDebugClient::clearBreakpoints(const std::string& script)
{
    m_breakpoints.erase(script);
    sendBreakpoints(script);
}

void ScriptDebugClient::renameBreakpoint(const std::string& script, const std::string& from, const std::string& to)
{
    const auto it = m_breakpoints.find(script);
    if (it == m_breakpoints.end() || !it->second.erase(from))
        return;
    if (!to.empty())
        it->second.insert(to);
    sendBreakpoints(script);
}

void ScriptDebugClient::sendBreakpoints(const std::string& script)
{
    if (m_state != State::Attached)
        return;
    Json nodes = Json::array();
    for (const std::string& n : breakpoints(script))
        nodes.push_back(n);
    send({{"type", "breakpoints"}, {"script", script}, {"nodes", std::move(nodes)}});
}

} // namespace tg::editor
