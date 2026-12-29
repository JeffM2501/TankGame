#pragma once

// Script debugging for the editor (Phase 10). A no-auth server started with
// --debug-port N listens there (encrypted like the game port) for editors.
// An editor picks a room; while it is attached, the room's scripts report
// which nodes ran with their pin values (sampled and capped, ten times a
// second), and pause at breakpoints. A paused room's simulation waits, and
// its players stay connected and see it frozen. Servers with accounts refuse
// --debug-port: debugging is for a local server.
//
// The protocol is JSON objects, one per packet, each with a "type":
//
//   editor -> server
//     hello        {version}
//     rooms        {}                         -> rooms
//     attach       {room}                     -> attached (or error)
//     detach       {}                         -> detached
//     breakpoints  {script, nodes: [ids]}     (replaces that script's; "function:node" is in every call)
//     trace        {on}
//     command      {command: continue | step | step_over | pause}
//
//   server -> editor
//     hello        {version, server}
//     rooms        {rooms: [{name, map, scripts: [keys]}]}
//     attached     {room, scripts: [{key, name, file}]}   (again whenever the room's scripts change)
//     detached     {reason}
//     trace        {nodes: [{script, node, count, in: [[pin, value]], out: [...], place}], dropped}
//     paused       {script, node, event, breakpoint, in: [[pin, value]], place}
//     resumed      {}
//     note         {text}
//     error        {text}
//
// A node in a function is named "call/node" and has a place: {function, id,
// calls: [[function, call node]]}, the calls outermost first ("" for the
// script's own graph). Other nodes have none. In an imported function the place
// also has {import, ownCalls}: its function file, and how many of the calls
// are in the script's own file (the rest are in the import). Breakpoints on
// the script "functions/<import>" stop in it whichever script calls it.
//
// A script's key is its name under data/scripts/ ("modes/ffa"), as the editor
// names it, or its file path if it lives elsewhere.

#include "net/Transport.h"
#include "script/Debugger.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tg::script
{
class Runtime;
}

namespace tg::game
{

class RoomManager;

using script::SCRIPT_DEBUG_VERSION;

// The protocol, without the network (tests drive it directly).
class ScriptDebugService
{
public:
    ScriptDebugService(RoomManager& rooms, std::filesystem::path dataDir);
    ~ScriptDebugService();
    ScriptDebugService(const ScriptDebugService&) = delete;
    ScriptDebugService& operator=(const ScriptDebugService&) = delete;

    using Outgoing = std::vector<std::pair<std::uint32_t, nlohmann::json>>;

    void Connect(std::uint32_t client);
    void Disconnect(std::uint32_t client); // detaches it
    void Handle(std::uint32_t client, const nlohmann::json& message);
    // Between ticks: follows attached rooms (closed, rebuilt), sends what
    // changed and, every traceInterval seconds, the trace.
    void Update(double now);
    [[nodiscard]] Outgoing TakeOutgoing()
    {
        return std::exchange(m_outgoing, {});
    }

    // A program's key (see above).
    [[nodiscard]] std::string KeyOf(const script::Program& program) const;

    double traceInterval = 0.1;

private:
    struct Client
    {
        std::string room; // attached to, or empty
        std::shared_ptr<script::DebugSession> session;
        script::Runtime* runtime = nullptr; // the room's runtime the session is set on
        std::uint64_t stopsSent = 0;
        bool pausedSent = false;
        double lastTrace = 0.0;
    };

    void Send(std::uint32_t client, nlohmann::json message);
    void Attach(std::uint32_t id, Client& client, const std::string& room);
    void Detach(std::uint32_t id, Client& client, const std::string& reason, bool tell);
    void Follow(std::uint32_t id, Client& client, double now);
    [[nodiscard]] nlohmann::json GetRoomList() const;
    [[nodiscard]] nlohmann::json ScriptsOf(const script::Runtime& runtime) const;

    RoomManager& m_rooms;
    std::filesystem::path m_scriptsDir;
    std::map<std::uint32_t, Client> m_clients;
    Outgoing m_outgoing;
};

// The service on its own port.
class ScriptDebugServer
{
public:
    ScriptDebugServer(RoomManager& rooms, std::filesystem::path dataDir);
    bool Listen(std::uint16_t port, const net::ServerIdentity& identity);
    // Call after each round of ticks.
    void Poll(double now);

private:
    ScriptDebugService m_service;
    net::EnetServerTransport m_transport;
    std::vector<net::TransportEvent> m_events;
};

} // namespace tg::game
