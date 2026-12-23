// Friends (Phase 9 milestone 5): the lists and chats the account service
// sends, the friends window, telling friends where we are, and sending our
// account's blocks to the game server.

#include "client/Game.h"

#include "core/Log.h"
#include "game/Chat.h"
#include "game/ClientSession.h"
#include "net/Messages.h"
#include "sim/Defs.h"

#include <algorithm>
#include <format>

namespace tg::client {

namespace {
constexpr std::size_t kMaxChatLinesPerFriend = 200;
constexpr double kPresenceSeconds = 1.0;
} // namespace

std::string Game::friendStatus(const online::FriendInfo& f) const
{
    if (!f.online)
        return "Offline";
    if (!f.inGame)
        return "In the menus";
    std::string where = f.room.empty() ? std::string("Playing") : "Playing in " + f.room;
    if (!f.serverName.empty())
        where += " on " + f.serverName;
    else if (f.serverId == 0)
        where += " on a local server";
    return where;
}

bool Game::accountBlocked(const std::string& name) const
{
    return m_serverId != 0 && std::any_of(m_friends.blocked.begin(), m_friends.blocked.end(),
                                          [&](const online::Person& p) { return game::sameName(p.name, name); });
}

void Game::refreshFriends()
{
    ui::FriendsState s;
    s.connected = m_socialOpen;
    s.appearOffline = m_friends.appearOffline;
    for (const online::FriendInfo& f : m_friends.friends) {
        ui::FriendRow row;
        row.id = f.id;
        row.name = f.name;
        row.status = friendStatus(f);
        row.online = f.online;
        const auto unread = m_friendUnread.find(f.id);
        row.unread = unread == m_friendUnread.end() ? 0 : unread->second;
        s.friends.push_back(std::move(row));
    }
    // Online friends first, then by name.
    std::stable_sort(s.friends.begin(), s.friends.end(),
                     [](const ui::FriendRow& a, const ui::FriendRow& b) { return a.online && !b.online; });
    const auto people = [](const std::vector<online::Person>& from) {
        std::vector<ui::PersonRow> rows;
        for (const online::Person& p : from)
            rows.push_back({p.id, p.name});
        return rows;
    };
    s.incoming = people(m_friends.incoming);
    s.outgoing = people(m_friends.outgoing);
    s.blocked = people(m_friends.blocked);
    const auto selected = std::find_if(m_friends.friends.begin(), m_friends.friends.end(),
                                       [&](const online::FriendInfo& f) { return f.id == m_selectedFriend; });
    if (selected != m_friends.friends.end()) {
        s.selected = selected->id;
        s.selectedName = selected->name;
        s.selectedStatus = friendStatus(*selected);
        if (const auto chat = m_friendChats.find(selected->id); chat != m_friendChats.end())
            s.conversation = chat->second;
    }
    s.note = m_friendsNote;
    s.noteBad = m_friendsNoteBad;
    m_ui.setFriends(s);
}

void Game::openFriends()
{
    if (!m_central || !m_central->signedIn()) {
        notify(ui::MessageKind::Info, m_central ? "Sign in from the main menu to have friends"
                                                : "Friends need the account service (--central URL)");
        return;
    }
    m_central->refreshFriends();
    if (m_selectedFriend != 0)
        m_friendUnread.erase(m_selectedFriend);
    refreshFriends();
    m_ui.showFriends();
    setMouseCaptured(false);
}

void Game::forgetFriends()
{
    m_accountId = 0;
    m_accountName.clear();
    m_friends = {};
    m_friendChats.clear();
    m_friendUnread.clear();
    m_selectedFriend = 0;
    m_friendsNote.clear();
    m_socialOpen = false;
    m_ui.hideFriends();
    m_ui.setFriendsAvailable(false);
    sendBlockList(); // an empty list: the server forgets our blocks
}

void Game::sendBlockList()
{
    if (!m_session || !m_transport || m_serverId == 0)
        return; // no-auth servers have no accounts to block
    net::BlockList list;
    for (const online::Person& p : m_friends.blocked)
        list.accounts.push_back(p.id);
    m_transport->send(net::encode(list), true);
}

void Game::updatePresence()
{
    if (!m_central || !m_central->signedIn())
        return;
    const double now = monotonicSeconds();
    if (now - m_presenceAt < kPresenceSeconds)
        return;
    m_presenceAt = now;
    if (!m_session) {
        m_central->setWhere(0, false, ""); // the menus, or playing offline: nothing to show
        return;
    }
    std::string room;
    if (const auto& list = m_session->roomList()) {
        const auto it = std::find_if(list->rooms.begin(), list->rooms.end(),
                                     [&](const net::RoomInfo& r) { return r.id == list->yourRoom; });
        if (it != list->rooms.end())
            room = it->name;
    }
    if (room.empty() && inGame())
        room = std::format("{} on {}", sim::modeName(world().rules().mode), world().map().name);
    m_central->setWhere(m_serverId, true, room);
}

void Game::onFriendsEvent(online::CentralEvent& e)
{
    using Kind = online::CentralEvent::Kind;
    switch (e.kind) {
    case Kind::Friends: {
        const bool blocksChanged = [&] {
            if (e.friends.blocked.size() != m_friends.blocked.size())
                return true;
            for (std::size_t i = 0; i < e.friends.blocked.size(); ++i)
                if (e.friends.blocked[i].id != m_friends.blocked[i].id)
                    return true;
            return false;
        }();
        const std::size_t incomingBefore = m_friends.incoming.size();
        m_friends = std::move(e.friends);
        if (m_friends.incoming.size() > incomingBefore && !m_ui.friendsOpen())
            notify(ui::MessageKind::Info, "New friend request: F9 to answer");
        if (blocksChanged)
            sendBlockList();
        break;
    }
    case Kind::Presence: {
        for (online::FriendInfo& f : m_friends.friends)
            if (f.id == e.presence.id) {
                const bool cameOnline = e.presence.online && !f.online;
                const std::string name = f.name;
                f = e.presence;
                f.name = name; // presence messages carry no name
                if (cameOnline && !m_ui.friendsOpen())
                    notify(ui::MessageKind::Info, name + " is online");
            }
        break;
    }
    case Kind::FriendChat: {
        auto& lines = m_friendChats[e.chat.with];
        std::string who = e.chat.outgoing ? m_accountName : e.chat.name;
        if (!e.chat.outgoing) {
            if (const auto f = std::find_if(m_friends.friends.begin(), m_friends.friends.end(),
                                            [&](const online::FriendInfo& x) { return x.id == e.chat.with; });
                f != m_friends.friends.end())
                who = f->name;
        }
        lines.push_back({who, e.chat.text, e.chat.outgoing, false});
        if (lines.size() > kMaxChatLinesPerFriend)
            lines.erase(lines.begin());
        if (!e.chat.outgoing) {
            const bool reading = m_ui.friendsOpen() && m_selectedFriend == e.chat.with;
            if (!reading) {
                ++m_friendUnread[e.chat.with];
                m_ui.pushChat("[Friend] " + who + ":", "#7fe0a0", e.chat.text, "#d6f5e0");
                if (!inGame())
                    notify(ui::MessageKind::Info, who + " messaged you: F9 to answer");
            }
        }
        break;
    }
    case Kind::FriendChatRefused: {
        std::string why = "Not sent";
        if (e.text == "offline")
            why = "Not sent: they're offline";
        else if (e.text == "not_friends")
            why = "Not sent: you aren't friends";
        else if (e.text == "too_fast")
            why = "Not sent: you're sending messages too quickly";
        else if (e.text == "empty")
            why = "Nothing to send";
        else if (e.text == "muted")
            why = "Not sent: the moderators have muted your account";
        m_friendChats[e.chat.with].push_back({"", why, false, true});
        break;
    }
    case Kind::FriendNotice:
        m_friendsNote = e.text;
        m_friendsNoteBad = !e.ok;
        if (!m_ui.friendsOpen())
            chatNote(e.text);
        break;
    case Kind::Social:
        m_socialOpen = e.ok;
        TG_INFO("friends socket {}", e.ok ? "open" : "closed");
        if (e.ok)
            m_presenceAt = -1e9; // say where we are again
        break;
    default:
        break;
    }
    refreshFriends();
}

void Game::handleFriendAction(const ui::UiAction& a)
{
    using Kind = ui::UiAction::Kind;
    if (a.kind == Kind::OpenFriends) {
        openFriends();
        return;
    }
    if (a.kind == Kind::FriendsClosed) {
        if (!m_ui.overlayOpen() && inGame() && !m_options.autopilot)
            setMouseCaptured(true);
        return;
    }
    if (!m_central || !m_central->signedIn())
        return;
    switch (a.kind) {
    case Kind::FriendAdd: {
        const std::string name = game::cleanText(a.name, net::kMaxPlayerNameLength, net::kMaxPlayerNameLength);
        if (!name.empty())
            m_central->requestFriend(name);
        break;
    }
    case Kind::FriendAccept:
        m_central->acceptFriend(a.accountId);
        break;
    case Kind::FriendDecline:
        m_central->removeFriendRequest(a.accountId);
        break;
    case Kind::FriendSelect:
        m_selectedFriend = a.accountId;
        m_friendUnread.erase(a.accountId);
        break;
    case Kind::FriendRemove:
        m_central->unfriend(a.accountId);
        if (m_selectedFriend == a.accountId)
            m_selectedFriend = 0;
        break;
    case Kind::FriendBlock:
        m_central->block(a.accountId);
        if (m_selectedFriend == a.accountId)
            m_selectedFriend = 0;
        break;
    case Kind::FriendUnblock:
        m_central->unblock(a.accountId);
        break;
    case Kind::FriendSend: {
        const std::string text = game::cleanText(a.text, net::kMaxChatLength, net::kMaxChatBytes);
        if (text.empty())
            break;
        if (!m_central->sendFriendChat(a.accountId, text))
            m_friendChats[a.accountId].push_back({"", "Not sent: not connected to the account service", false, true});
        break;
    }
    case Kind::FriendAppearOffline:
        m_central->setAppearOffline(a.flag);
        break;
    default:
        break;
    }
    refreshFriends();
}

} // namespace tg::client
