#pragma once

// A server inside the client, for a match against bots: one room, ticked on a
// thread of its own, that only this computer can reach (it listens on
// 127.0.0.1, so no firewall asks about it) and that takes one player. The
// client joins it like any --no-auth server, so a bot match plays exactly as
// it would online.

#include "game/RoomManager.h"
#include "net/Transport.h"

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
    // Builds the room and starts. Nullptr (and *error) if the room won't build
    // or there is no port. `defs` must outlive the server. Needs ENet initialized.
    static std::unique_ptr<LocalServer> Start(const sim::Defs& defs, const std::filesystem::path& dataDir,
                                              const RoomSpec& room, std::string* error);
    ~LocalServer(); // stops it
    LocalServer(const LocalServer&) = delete;
    LocalServer& operator=(const LocalServer&) = delete;

    // The UDP port on 127.0.0.1, whichever was free.
    [[nodiscard]] std::uint16_t Port() const
    {
        return m_port;
    }

private:
    LocalServer(const sim::Defs& defs, const std::filesystem::path& dataDir) : m_rooms(defs, dataDir)
    {
    }
    void Run();

    // The thread's alone, once it runs.
    RoomManager m_rooms;
    net::EnetServerTransport m_transport;

    std::uint16_t m_port = 0;
    std::atomic<bool> m_quit{false};
    std::thread m_thread;
};

} // namespace tg::game
