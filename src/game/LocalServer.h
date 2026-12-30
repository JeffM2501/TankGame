#pragma once

// A server inside the client, for a match against bots: one room, that only
// this computer can reach and that takes one player. The client joins it like
// any --no-auth server, so a bot match plays exactly as it would online.
//
// On desktop it ticks on a thread of its own and listens on 127.0.0.1 (so no
// firewall asks about it). A browser has neither threads nor UDP: there it is
// reached in memory, and ticks when the client calls Step().

#include "game/RoomManager.h"
#include "net/Transport.h"

#include "core/FixedTimestep.h"
#include "sim/SimConfig.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

namespace tg::game
{

class LocalServer
{
public:
    enum class Runs
    {
        THREADED,
        STEPPED
    };
#ifdef __EMSCRIPTEN__
    static constexpr Runs DEFAULT_RUNS = Runs::STEPPED;
#else
    static constexpr Runs DEFAULT_RUNS = Runs::THREADED;
#endif

    // Builds the room and starts. Nullptr (and *error) if the room won't build
    // or there is no port. `defs` must outlive the server. Threaded, it needs
    // ENet initialized.
    static std::unique_ptr<LocalServer> Start(const sim::Defs& defs, const std::filesystem::path& dataDir,
                                              const RoomSpec& room, std::string* error, Runs runs = DEFAULT_RUNS);
    ~LocalServer(); // stops it
    LocalServer(const LocalServer&) = delete;
    LocalServer& operator=(const LocalServer&) = delete;

    // A transport that can connect to it: to 127.0.0.1 and Port().
    [[nodiscard]] std::unique_ptr<net::ClientTransport> MakeClientTransport() const;

    [[nodiscard]] bool Stepped() const
    {
        return !m_thread.joinable();
    }
    // Stepped: takes what the client sent, runs the ticks that are due and
    // sends their results. Call it every frame. Threaded: does nothing.
    void Step();

    // The UDP port on 127.0.0.1, whichever was free (0 when stepped).
    [[nodiscard]] std::uint16_t Port() const
    {
        return m_port;
    }

private:
    LocalServer(const sim::Defs& defs, const std::filesystem::path& dataDir) : m_rooms(defs, dataDir)
    {
    }
    void Run();
    void Serve(std::uint32_t waitMs); // waits at most that long for the client

    // The thread's alone, once it runs.
    RoomManager m_rooms;
    std::unique_ptr<net::ServerTransport> m_transport;
    FixedTimestep m_clock{sim::TICK_RATE};
    double m_last = 0.0;

    std::uint16_t m_port = 0;
    std::atomic<bool> m_quit{false};
    std::thread m_thread;
};

} // namespace tg::game
