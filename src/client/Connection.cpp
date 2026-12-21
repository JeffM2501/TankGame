#include "client/Connection.h"

#include "core/Log.h"
#include "net/Messages.h"
#include "net/Net.h"

#include <enet/enet.h>

#include <span>

namespace tg::client {

Connection::~Connection()
{
    disconnect();
    if (m_host)
        enet_host_destroy(m_host);
}

bool Connection::start(const std::string& hostName, std::uint16_t port, std::string playerName)
{
    m_playerName = std::move(playerName);
    m_host = enet_host_create(nullptr, 1, tg::net::kChannelCount, 0, 0);
    if (!m_host)
        return false;
    ENetAddress address{};
    if (enet_address_set_host(&address, hostName.c_str()) != 0) {
        TG_ERROR("cannot resolve '{}'", hostName);
        return false;
    }
    address.port = port;
    m_peer = enet_host_connect(m_host, &address, tg::net::kChannelCount, 0);
    TG_INFO("connecting to {}:{}", hostName, port);
    return m_peer != nullptr;
}

void Connection::poll()
{
    if (!m_host)
        return;
    ENetEvent ev;
    while (enet_host_service(m_host, &ev, 0) > 0) {
        switch (ev.type) {
        case ENET_EVENT_TYPE_CONNECT: {
            TG_INFO("connected, sending Hello");
            const auto bytes = tg::net::encode(tg::net::Hello{tg::net::kProtocolVersion, m_playerName});
            enet_peer_send(m_peer, tg::net::kChannelReliable,
                           enet_packet_create(bytes.data(), bytes.size(), ENET_PACKET_FLAG_RELIABLE));
            break;
        }
        case ENET_EVENT_TYPE_RECEIVE: {
            const std::span<const std::uint8_t> bytes(ev.packet->data, ev.packet->dataLength);
            if (const auto welcome = tg::net::decodeWelcome(bytes))
                TG_INFO("welcomed as client {} (server ticks at {}/s)", welcome->clientId, welcome->tickRate);
            else
                TG_WARN("unexpected packet ({} bytes)", bytes.size());
            enet_packet_destroy(ev.packet);
            break;
        }
        case ENET_EVENT_TYPE_DISCONNECT:
            TG_INFO("disconnected from server");
            m_peer = nullptr;
            break;
        default:
            break;
        }
    }
}

void Connection::disconnect()
{
    if (m_peer) {
        enet_peer_disconnect_now(m_peer, 0);
        m_peer = nullptr;
    }
}

} // namespace tg::client
