#pragma once

// A server and one client in the same program, without a network: what one
// sends, the other gets at its next Poll(), in order and unchanged. For
// matches against bots in a browser (game/LocalServer.h), which has no UDP.
// Both ends belong to one thread; nothing here is locked.

#include "net/Transport.h"

#include <memory>

namespace tg::net
{

struct MemoryLink;

class MemoryServerTransport : public ServerTransport
{
public:
    MemoryServerTransport();
    ~MemoryServerTransport() override;

    // The client's end. One connection at a time, however many are made.
    [[nodiscard]] std::unique_ptr<ClientTransport> MakeClient() const;

    void Poll(std::vector<TransportEvent>& out, std::uint32_t waitMs = 0) override; // never waits
    void Send(std::uint32_t peerId, std::span<const std::uint8_t> bytes, bool reliable) override;
    [[nodiscard]] std::vector<PeerStats> Stats() const override;
    [[nodiscard]] std::uint32_t AddressOf(std::uint32_t peerId) const override; // 127.0.0.1
    void DisconnectLater(std::uint32_t peerId) override;
    void Flush() override
    {
    }
    void Shutdown() override;

private:
    std::shared_ptr<MemoryLink> m_link;
};

} // namespace tg::net
