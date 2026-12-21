#pragma once

// Client side of the server connection. Phase 1 only performs the Hello/Welcome
// handshake; gameplay runs offline until Phase 2.

#include <cstdint>
#include <string>

struct _ENetHost;
struct _ENetPeer;

namespace tg::client {

class Connection {
public:
    Connection() = default;
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    bool start(const std::string& hostName, std::uint16_t port, std::string playerName);
    void poll();
    void disconnect();

private:
    _ENetHost* m_host = nullptr;
    _ENetPeer* m_peer = nullptr;
    std::string m_playerName;
};

} // namespace tg::client
