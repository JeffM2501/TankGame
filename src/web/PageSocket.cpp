#include "web/PageSocket.h"

#include <emscripten.h>

// clang-format off

EM_JS(int, PageSocketOpen, (const char* url), {
    const all = (Module["pageSockets"] = Module["pageSockets"] || new Map());
    let socket;
    try {
        socket = new WebSocket(UTF8ToString(url));
    } catch (why) {
        console.warn("WebSocket: " + why.message);
        return 0;
    }
    const id = (Module["pageSocketIds"] = (Module["pageSocketIds"] ?? 0) + 1);
    const entry = { socket: socket, arrived: [] };
    socket.binaryType = "arraybuffer";
    socket.onmessage = (event) => entry.arrived.push(
        typeof event.data === "string" ? new TextEncoder().encode(event.data) : new Uint8Array(event.data));
    all.set(id, entry);
    return id;
});

// 0: opening, 1: open, 2: closing or closed
EM_JS(int, PageSocketState, (int id), {
    return Math.min(Module["pageSockets"].get(id).socket.readyState, 2);
});

EM_JS(int, PageSocketNextSize, (int id), {
    const arrived = Module["pageSockets"].get(id).arrived;
    return arrived.length > 0 ? arrived[0].length : -1;
});

EM_JS(void, PageSocketTake, (int id, std::uint8_t* to), {
    HEAPU8.set(Module["pageSockets"].get(id).arrived.shift(), to);
});

EM_JS(void, PageSocketSend, (int id, const std::uint8_t* bytes, int size, bool text), {
    const socket = Module["pageSockets"].get(id).socket;
    if (socket.readyState === 1) {
        const data = HEAPU8.slice(bytes, bytes + size);
        socket.send(text ? new TextDecoder().decode(data) : data);
    }
});

EM_JS(int, PageSocketUnsent, (int id), {
    return Module["pageSockets"].get(id).socket.bufferedAmount;
});

EM_JS(void, PageSocketClose, (int id, bool forget), {
    const entry = Module["pageSockets"].get(id);
    entry.socket.close();
    if (forget) {
        entry.socket.onmessage = null;
        Module["pageSockets"].delete(id);
    }
});

// clang-format on

namespace tg::web
{

PageSocket::~PageSocket()
{
    if (m_id != 0)
    {
        PageSocketClose(m_id, true);
    }
}

bool PageSocket::Open(const std::string& url)
{
    if (m_id != 0)
    {
        PageSocketClose(m_id, true);
    }
    m_id = PageSocketOpen(url.c_str());
    return m_id != 0;
}

net::MessageSocket::State PageSocket::GetState() const
{
    const int state = m_id != 0 ? PageSocketState(m_id) : 2;
    return state == 0 ? State::OPENING : state == 1 ? State::OPEN : State::CLOSED;
}

bool PageSocket::Take(std::vector<std::uint8_t>& out)
{
    const int size = m_id != 0 ? PageSocketNextSize(m_id) : -1;
    if (size < 0)
    {
        return false;
    }
    out.resize(static_cast<std::size_t>(size));
    PageSocketTake(m_id, out.data());
    return true;
}

void PageSocket::Send(std::span<const std::uint8_t> bytes)
{
    if (m_id != 0)
    {
        PageSocketSend(m_id, bytes.data(), static_cast<int>(bytes.size()), false);
    }
}

void PageSocket::SendText(const std::string& text)
{
    if (m_id != 0)
    {
        PageSocketSend(m_id, reinterpret_cast<const std::uint8_t*>(text.data()), static_cast<int>(text.size()), true);
    }
}

std::size_t PageSocket::Unsent() const
{
    return m_id != 0 ? static_cast<std::size_t>(PageSocketUnsent(m_id)) : 0;
}

void PageSocket::Close()
{
    if (m_id != 0)
    {
        PageSocketClose(m_id, false);
    }
}

} // namespace tg::web
