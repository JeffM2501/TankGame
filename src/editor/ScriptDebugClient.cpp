#include "editor/ScriptDebugClient.h"

#include "script/Debugger.h"

#include <charconv>

namespace tg::editor
{

using Json = nlohmann::json;

ScriptDebugClient::ScriptDebugClient() = default;

ScriptDebugClient::~ScriptDebugClient()
{
    Disconnect();
}

bool ScriptDebugClient::Connect(const std::string& address, std::uint16_t defaultPort, std::string* error)
{
    Disconnect();
    std::string host = address;
    std::uint16_t port = defaultPort;
    if (const auto colon = address.rfind(':'); colon != std::string::npos)
    {
        host = address.substr(0, colon);
        const std::string digits = address.substr(colon + 1);
        const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), port);
        if (ec != std::errc{} || ptr != digits.data() + digits.size() || port == 0)
        {
            *error = "'" + digits + "' is not a port";
            return false;
        }
    }
    if (host.empty())
    {
        host = "127.0.0.1";
    }
    if (!m_enet.Ok())
    {
        *error = "the network library didn't start";
        return false;
    }
    m_transport = std::make_unique<net::EnetClientTransport>();
    if (!m_transport->Connect(host, port))
    {
        m_transport.reset();
        *error = "can't reach " + host;
        return false;
    }
    m_address = host + ":" + std::to_string(port);
    m_state = State::CONNECTING;
    m_startedAt = m_now;
    return true;
}

void ScriptDebugClient::Disconnect()
{
    if (m_transport)
    {
        if (m_state == State::ATTACHED)
        {
            Send({{"type", "detach"}});
        }
        m_transport->Disconnect();
        m_transport.reset();
        Line(false, "debugger: disconnected from " + m_address);
    }
    m_state = State::IDLE;
    m_rooms.clear();
    m_room.clear();
    m_scripts.clear();
    m_trace.clear();
    m_stop.reset();
}

void ScriptDebugClient::Send(const Json& message)
{
    if (!m_transport)
    {
        return;
    }
    const std::string text = message.dump();
    m_transport->Send(std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()), true);
}

void ScriptDebugClient::Attach(const std::string& room)
{
    m_wantRoom = room;
    if (m_state == State::CONNECTED || m_state == State::ATTACHED)
    {
        Send({{"type", "attach"}, {"room", room}});
    }
}

void ScriptDebugClient::Detach()
{
    m_wantRoom.clear();
    if (m_state == State::ATTACHED)
    {
        Send({{"type", "detach"}});
    }
}

void ScriptDebugClient::RefreshRooms()
{
    if (m_state == State::CONNECTED || m_state == State::ATTACHED)
    {
        Send({{"type", "rooms"}});
    }
}

void ScriptDebugClient::SetTracing(bool on)
{
    m_tracing = on;
    if (m_state == State::ATTACHED)
    {
        Send({{"type", "trace"}, {"on", on}});
    }
}

void ScriptDebugClient::SendCommand(const char* command)
{
    if (m_state == State::ATTACHED)
    {
        Send({{"type", "command"}, {"command", command}});
    }
}

void ScriptDebugClient::Update(double now)
{
    m_now = now;
    if (!m_transport)
    {
        return;
    }
    m_events.clear();
    m_transport->Poll(m_events, 0);
    for (net::TransportEvent& ev : m_events)
    {
        switch (ev.type)
        {
        case net::TransportEvent::Type::CONNECTED:
            Send({{"type", "hello"}, {"version", script::SCRIPT_DEBUG_VERSION}});
            break;
        case net::TransportEvent::Type::DISCONNECTED:
        {
            const std::string why = ev.reason.empty() ? std::string("the connection closed") : ev.reason;
            const bool wasUp = m_state != State::CONNECTING;
            m_transport.reset();
            Line(true, "debugger: " + (wasUp ? why : "no debug server at " + m_address + " (" + why + ")"));
            Disconnect();
            return;
        }
        case net::TransportEvent::Type::PACKET:
        {
            const Json message = Json::parse(std::string(ev.bytes.begin(), ev.bytes.end()), nullptr, false);
            if (message.is_object())
            {
                Receive(message, now);
            }
            break;
        }
        }
        if (!m_transport)
        {
            return;
        }
    }
}

std::vector<ScriptDebugClient::Pin> ScriptDebugClient::Pins(const Json& list)
{
    std::vector<Pin> out;
    if (list.is_array())
    {
        for (const Json& p : list)
        {
            if (p.is_array() && p.size() == 2 && p[0].is_string() && p[1].is_string())
            {
                out.push_back({p[0].get<std::string>(), p[1].get<std::string>()});
            }
        }
    }
    return out;
}

ScriptDebugClient::Place ScriptDebugClient::PlaceOf(const Json& message, const std::string& node)
{
    Place p;
    p.id = node;
    const auto it = message.find("place");
    if (it == message.end() || !it->is_object())
    {
        return p;
    }
    p.function = it->value("function", std::string());
    p.id = it->value("id", std::string());
    for (const Pin& c : Pins(it->value("calls", Json::array())))
    {
        p.calls.emplace_back(c.pin, c.value);
    }
    p.import = it->value("import", std::string());
    p.ownCalls = std::min(it->value("ownCalls", p.calls.size()), p.calls.size());
    return p;
}

std::string ScriptDebugClient::Place::Call() const
{
    std::string s;
    for (const auto& [in, node] : calls)
    {
        s += (s.empty() ? "" : "/") + node;
    }
    return script.empty() ? s : script + ": " + s;
}

std::optional<ScriptDebugClient::Place> ScriptDebugClient::GetStopIn(const std::string& key) const
{
    if (!m_stop)
    {
        return std::nullopt;
    }
    if (m_stop->script == key)
    {
        return m_stop->place;
    }
    if (!m_stop->place.import.empty() && script::FunctionFileName(m_stop->place.import) == key)
    {
        Place p = m_stop->place;
        p.script = m_stop->script;
        return p;
    }
    return std::nullopt;
}

void ScriptDebugClient::Receive(const Json& m, double now)
{
    const std::string type = m.value("type", std::string());
    if (type == "hello")
    {
        m_state = State::CONNECTED;
        m_server = m.value("server", std::string());
        Line(false, "debugger: connected to " + m_address + " (" + m_server + ")");
        Send({{"type", "rooms"}});
        if (!m_wantRoom.empty())
        {
            Send({{"type", "attach"}, {"room", m_wantRoom}});
        }
    }
    else if (type == "rooms")
    {
        m_rooms.clear();
        for (const Json& r : m.value("rooms", Json::array()))
        {
            Room room;
            room.name = r.value("name", std::string());
            room.map = r.value("map", std::string());
            for (const Json& s : r.value("scripts", Json::array()))
            {
                if (s.is_string())
                {
                    room.scripts.push_back(s.get<std::string>());
                }
            }
            m_rooms.push_back(std::move(room));
        }
    }
    else if (type == "attached")
    {
        const std::string room = m.value("room", std::string());
        if (m_state != State::ATTACHED || room != m_room)
        {
            Line(false, "debugger: attached to room '" + room + "'");
        }
        m_state = State::ATTACHED;
        m_room = room;
        m_scripts.clear();
        for (const Json& s : m.value("scripts", Json::array()))
        {
            m_scripts.push_back(
                {s.value("key", std::string()), s.value("name", std::string()), s.value("file", std::string())});
        }
        m_trace.clear();
        m_stop.reset();
        Send({{"type", "trace"}, {"on", m_tracing}});
        for (const auto& [script, nodes] : m_breakpoints)
        {
            SendBreakpoints(script);
        }
    }
    else if (type == "detached")
    {
        Line(false, "debugger: left room '" + m_room + "' (" + m.value("reason", std::string()) + ")");
        m_state = State::CONNECTED;
        m_room.clear();
        m_scripts.clear();
        m_trace.clear();
        m_stop.reset();
    }
    else if (type == "trace")
    {
        for (const Json& n : m.value("nodes", Json::array()))
        {
            const std::string node = n.value("node", std::string());
            const std::string script = n.value("script", std::string());
            Place place = PlaceOf(n, node);
            const bool shared = !place.import.empty();
            if (shared)
            { // kept with its function file: that is what shows it
                place.script = script;
            }
            NodeRun& run =
                shared ? m_trace[script::FunctionFileName(place.import)][script + "|" + node] : m_trace[script][node];
            run.place = std::move(place);
            run.count += n.value("count", 0u);
            run.lastSeen = now;
            run.inputs = Pins(n.value("in", Json::array()));
            run.outputs = Pins(n.value("out", Json::array()));
        }
    }
    else if (type == "paused")
    {
        Stop s;
        s.script = m.value("script", std::string());
        s.node = m.value("node", std::string());
        s.place = PlaceOf(m, s.node);
        s.event = m.value("event", std::string());
        s.breakpoint = m.value("breakpoint", false);
        s.inputs = Pins(m.value("in", Json::array()));
        m_stop = std::move(s);
        m_newStop = true;
    }
    else if (type == "resumed")
    {
        m_stop.reset();
    }
    else if (type == "note")
    {
        Line(false, "debugger: " + m.value("text", std::string()));
    }
    else if (type == "error")
    {
        Line(true, "debugger: " + m.value("text", std::string()));
    }
}

const ScriptDebugClient::Script* ScriptDebugClient::GetScript(const std::string& key) const
{
    for (const Script& s : m_scripts)
    {
        if (s.key == key)
        {
            return &s;
        }
    }
    return nullptr;
}

const std::map<std::string, ScriptDebugClient::NodeRun>& ScriptDebugClient::GetTrace(const std::string& script) const
{
    static const std::map<std::string, NodeRun> NONE;
    const auto it = m_trace.find(script);
    return it == m_trace.end() ? NONE : it->second;
}

bool ScriptDebugClient::HasBreakpoint(const std::string& script, const std::string& node) const
{
    const auto it = m_breakpoints.find(script);
    return it != m_breakpoints.end() && it->second.contains(node);
}

const std::set<std::string>& ScriptDebugClient::Breakpoints(const std::string& script) const
{
    static const std::set<std::string> NONE;
    const auto it = m_breakpoints.find(script);
    return it == m_breakpoints.end() ? NONE : it->second;
}

void ScriptDebugClient::ToggleBreakpoint(const std::string& script, const std::string& node)
{
    auto& nodes = m_breakpoints[script];
    if (!nodes.erase(node))
    {
        nodes.insert(node);
    }
    SendBreakpoints(script);
}

void ScriptDebugClient::ClearBreakpoints(const std::string& script)
{
    m_breakpoints.erase(script);
    SendBreakpoints(script);
}

void ScriptDebugClient::RenameBreakpoint(const std::string& script, const std::string& from, const std::string& to)
{
    const auto it = m_breakpoints.find(script);
    if (it == m_breakpoints.end() || !it->second.erase(from))
    {
        return;
    }
    if (!to.empty())
    {
        it->second.insert(to);
    }
    SendBreakpoints(script);
}

void ScriptDebugClient::RenameFunction(const std::string& script, const std::string& from, const std::string& to)
{
    const auto it = m_breakpoints.find(script);
    if (it == m_breakpoints.end())
    {
        return;
    }
    std::set<std::string> nodes;
    for (const std::string& id : it->second)
    {
        if (!id.starts_with(from + ":"))
        {
            nodes.insert(id);
        }
        else if (!to.empty())
        {
            nodes.insert(to + id.substr(from.size()));
        }
    }
    if (nodes != it->second)
    {
        it->second = std::move(nodes);
        SendBreakpoints(script);
    }
}

void ScriptDebugClient::MoveFunction(const std::string& from, const std::string& to, const std::string& function)
{
    std::set<std::string> moved;
    for (const std::string& id : Breakpoints(from))
    {
        if (id.starts_with(function + ":"))
        {
            moved.insert(id);
        }
    }
    if (!moved.empty())
    {
        m_breakpoints[to].merge(moved);
        SendBreakpoints(to);
    }
    RenameFunction(from, function, {});
}

void ScriptDebugClient::SendBreakpoints(const std::string& script)
{
    if (m_state != State::ATTACHED)
    {
        return;
    }
    Json nodes = Json::array();
    for (const std::string& n : Breakpoints(script))
    {
        nodes.push_back(n);
    }
    Send({{"type", "breakpoints"}, {"script", script}, {"nodes", std::move(nodes)}});
}

} // namespace tg::editor
