#pragma once

// A WebSocket of the page's. What arrives waits in the page until it is taken.

#include "net/SocketClient.h"

#include <string>
#include <vector>

namespace tg::web
{

class PageSocket : public net::MessageSocket
{
public:
    PageSocket() = default;
    ~PageSocket() override;

    // False if the browser won't try (ws:// from an https page, say).
    bool Open(const std::string& url) override;
    [[nodiscard]] State GetState() const override;
    bool Take(std::vector<std::uint8_t>& out) override; // text messages come as UTF-8
    void Send(std::span<const std::uint8_t> bytes) override;
    void SendText(const std::string& text);
    [[nodiscard]] std::size_t Unsent() const override;
    void Close() override;

private:
    int m_id = 0; // the page's number for it; 0: none
};

} // namespace tg::web
