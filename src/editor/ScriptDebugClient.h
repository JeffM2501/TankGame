#pragma once

// The editor's end of script debugging (see game/ScriptDebug.h for the
// protocol): connects to a server's debug port, lists its rooms, attaches to
// one, and keeps what the server says for the panels and the graph canvas to
// show: the room's scripts, the trace (per script and node), where the room
// is paused, and notes. Breakpoints live here, so they last across
// connections; they are sent whenever they change and on attaching.

#include "net/Net.h"
#include "net/Transport.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace tg::editor {

class ScriptDebugClient {
public:
    enum class State : std::uint8_t { Idle, Connecting, Connected, Attached };

    struct Script {
        std::string key;  // its name under data/scripts/, or its file
        std::string name; // its title
        std::string file;
    };
    struct Pin {
        std::string pin;
        std::string value;
    };
    struct NodeRun {
        std::uint64_t count = 0; // runs since attaching
        double lastSeen = -1e9;  // when the last trace with it came (the client's clock)
        std::vector<Pin> inputs, outputs;
    };
    struct Stop {
        std::string script, node, event;
        bool breakpoint = false;
        std::vector<Pin> inputs;
    };
    struct Room {
        std::string name, map;
        std::vector<std::string> scripts;
    };

    ScriptDebugClient();
    ~ScriptDebugClient();

    // "host:port" or just a host (the port is then `defaultPort`).
    bool connect(const std::string& address, std::uint16_t defaultPort, std::string* error);
    void disconnect();
    void attach(const std::string& room);
    void detach();
    void refreshRooms();
    void setTracing(bool on);
    void command(const char* command); // continue, step, step_over, pause
    // Each frame: reads what came in. `now` is seconds on any steady clock.
    void update(double now);

    [[nodiscard]] State state() const { return m_state; }
    [[nodiscard]] const std::string& address() const { return m_address; }
    [[nodiscard]] const std::string& server() const { return m_server; }
    [[nodiscard]] const std::vector<Room>& rooms() const { return m_rooms; }
    [[nodiscard]] const std::string& room() const { return m_room; }
    [[nodiscard]] const std::vector<Script>& scripts() const { return m_scripts; }
    [[nodiscard]] const Script* script(const std::string& key) const;
    [[nodiscard]] const std::optional<Stop>& stop() const { return m_stop; }
    [[nodiscard]] bool tracing() const { return m_tracing; }
    // What ran of a script: node id -> runs (empty if none, or not attached).
    [[nodiscard]] const std::map<std::string, NodeRun>& trace(const std::string& script) const;
    // Lines for the log (connection news, notes, errors), oldest first.
    [[nodiscard]] std::vector<std::pair<bool, std::string>> takeLines() { return std::exchange(m_lines, {}); }
    // Set once when it pauses (the editor shows where).
    [[nodiscard]] bool takeNewStop() { return std::exchange(m_newStop, false); }

    // Breakpoints, by script key.
    [[nodiscard]] bool hasBreakpoint(const std::string& script, const std::string& node) const;
    void toggleBreakpoint(const std::string& script, const std::string& node);
    void clearBreakpoints(const std::string& script);
    [[nodiscard]] const std::set<std::string>& breakpoints(const std::string& script) const;
    // A node renamed or deleted in the editor.
    void renameBreakpoint(const std::string& script, const std::string& from, const std::string& to);

private:
    void send(const nlohmann::json& message);
    void receive(const nlohmann::json& message, double now);
    void sendBreakpoints(const std::string& script);
    void line(bool bad, std::string text) { m_lines.emplace_back(bad, std::move(text)); }
    static std::vector<Pin> pins(const nlohmann::json& list);

    net::EnetLibrary m_enet;
    std::unique_ptr<net::EnetClientTransport> m_transport;
    std::vector<net::TransportEvent> m_events;
    State m_state = State::Idle;
    std::string m_address, m_server, m_room, m_wantRoom;
    std::vector<Room> m_rooms;
    std::vector<Script> m_scripts;
    std::map<std::string, std::map<std::string, NodeRun>> m_trace;
    std::map<std::string, std::set<std::string>> m_breakpoints;
    std::optional<Stop> m_stop;
    bool m_newStop = false;
    bool m_tracing = true;
    double m_startedAt = 0.0;
    double m_now = 0.0;
    std::vector<std::pair<bool, std::string>> m_lines;
};

} // namespace tg::editor
