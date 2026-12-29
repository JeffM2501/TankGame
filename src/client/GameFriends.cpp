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

namespace tg::client
{

namespace
{
constexpr std::size_t MAX_CHAT_LINES_PER_FRIEND = 200;
constexpr double PRESENCE_SECONDS = 1.0;
} // namespace

std::string Game::FriendStatus(const online::FriendInfo& f) const
{
    if (!f.online)
    {
        return "Offline";
    }
    if (!f.inGame)
    {
        return "In the menus";
    }
    std::string where = f.room.empty() ? std::string("Playing") : "Playing in " + f.room;
    if (!f.serverName.empty())
    {
        where += " on " + f.serverName;
    }
    else if (f.serverId == 0)
    {
        where += " on a local server";
    }
    return where;
}

bool Game::AccountBlocked(const std::string& name) const
{
    return m_serverId != 0 && std::any_of(m_friends.blocked.begin(), m_friends.blocked.end(),
                                          [&](const online::Person& p)
                                          {
                                              return game::SameName(p.name, name);
                                          });
}

void Game::RefreshFriends()
{
    ui::FriendsState s;
    s.connected = m_socialOpen;
    s.appearOffline = m_friends.appearOffline;
    for (const online::FriendInfo& f : m_friends.friends)
    {
        ui::FriendRow row;
        row.id = f.id;
        row.name = f.name;
        row.status = FriendStatus(f);
        row.online = f.online;
        const auto unread = m_friendUnread.find(f.id);
        row.unread = unread == m_friendUnread.end() ? 0 : unread->second;
        s.friends.push_back(std::move(row));
    }
    // Online friends first, then by name.
    std::stable_sort(s.friends.begin(), s.friends.end(),
                     [](const ui::FriendRow& a, const ui::FriendRow& b)
                     {
                         return a.online && !b.online;
                     });
    const auto people = [](const std::vector<online::Person>& from)
    {
        std::vector<ui::PersonRow> rows;
        for (const online::Person& p : from)
        {
            rows.push_back({p.id, p.name});
        }
        return rows;
    };
    s.incoming = people(m_friends.incoming);
    s.outgoing = people(m_friends.outgoing);
    s.blocked = people(m_friends.blocked);
    const auto selected = std::find_if(m_friends.friends.begin(), m_friends.friends.end(),
                                       [&](const online::FriendInfo& f)
                                       {
                                           return f.id == m_selectedFriend;
                                       });
    if (selected != m_friends.friends.end())
    {
        s.selected = selected->id;
        s.selectedName = selected->name;
        s.selectedStatus = FriendStatus(*selected);
        if (const auto chat = m_friendChats.find(selected->id); chat != m_friendChats.end())
        {
            s.conversation = chat->second;
        }
    }
    s.note = m_friendsNote;
    s.noteBad = m_friendsNoteBad;
    m_ui.SetFriends(s);
}

void Game::OpenFriends()
{
    if (!m_central || !m_central->SignedIn())
    {
        Notify(ui::MessageKind::INFO, m_central ? "Sign in from the main menu to have friends"
                                                : "Friends need the account service (--central URL)");
        return;
    }
    m_central->RefreshFriends();
    if (m_selectedFriend != 0)
    {
        m_friendUnread.erase(m_selectedFriend);
    }
    RefreshFriends();
    m_ui.ShowFriends();
    SetMouseCaptured(false);
}

void Game::ForgetFriends()
{
    m_accountId = 0;
    m_accountName.clear();
    m_friends = {};
    m_friendChats.clear();
    m_friendUnread.clear();
    m_selectedFriend = 0;
    m_friendsNote.clear();
    m_socialOpen = false;
    m_ui.HideFriends();
    m_ui.SetFriendsAvailable(false);
    SendBlockList(); // an empty list: the server forgets our blocks
}

void Game::SendBlockList()
{
    if (!m_session || !m_transport || m_serverId == 0)
    {
        return; // no-auth servers have no accounts to block
    }
    net::BlockList list;
    for (const online::Person& p : m_friends.blocked)
    {
        list.accounts.push_back(p.id);
    }
    m_transport->Send(net::Encode(list), true);
}

void Game::UpdatePresence()
{
    if (!m_central || !m_central->SignedIn())
    {
        return;
    }
    const double now = MonotonicSeconds();
    if (now - m_presenceAt < PRESENCE_SECONDS)
    {
        return;
    }
    m_presenceAt = now;
    if (!m_session)
    {
        m_central->SetWhere(0, false, ""); // the menus, or playing offline: nothing to show
        return;
    }
    std::string room;
    if (const auto& list = m_session->GetRoomList())
    {
        const auto it = std::find_if(list->rooms.begin(), list->rooms.end(),
                                     [&](const net::RoomInfo& r)
                                     {
                                         return r.id == list->yourRoom;
                                     });
        if (it != list->rooms.end())
        {
            room = it->name;
        }
    }
    if (room.empty() && InGame())
    {
        room = std::format("{} on {}", sim::ModeName(GetWorld().Rules().mode), GetWorld().GetMap().name);
    }
    m_central->SetWhere(m_serverId, true, room);
}

void Game::OnFriendsEvent(online::CentralEvent& e)
{
    using Kind = online::CentralEvent::Kind;
    switch (e.kind)
    {
    case Kind::FRIENDS:
    {
        const bool blocksChanged = [&]
        {
            if (e.friends.blocked.size() != m_friends.blocked.size())
            {
                return true;
            }
            for (std::size_t i = 0; i < e.friends.blocked.size(); ++i)
            {
                if (e.friends.blocked[i].id != m_friends.blocked[i].id)
                {
                    return true;
                }
            }
            return false;
        }();
        const std::size_t incomingBefore = m_friends.incoming.size();
        m_friends = std::move(e.friends);
        if (m_friends.incoming.size() > incomingBefore && !m_ui.FriendsOpen())
        {
            Notify(ui::MessageKind::INFO, "New friend request: open Friends to answer");
        }
        if (blocksChanged)
        {
            SendBlockList();
        }
        break;
    }
    case Kind::PRESENCE:
    {
        for (online::FriendInfo& f : m_friends.friends)
        {
            if (f.id == e.presence.id)
            {
                const bool cameOnline = e.presence.online && !f.online;
                const std::string name = f.name;
                f = e.presence;
                f.name = name; // presence messages carry no name
                if (cameOnline && !m_ui.FriendsOpen())
                {
                    Notify(ui::MessageKind::INFO, name + " is online");
                }
            }
        }
        break;
    }
    case Kind::FRIEND_CHAT:
    {
        auto& lines = m_friendChats[e.chat.with];
        std::string who = e.chat.outgoing ? m_accountName : e.chat.name;
        if (!e.chat.outgoing)
        {
            if (const auto f = std::find_if(m_friends.friends.begin(), m_friends.friends.end(),
                                            [&](const online::FriendInfo& x)
                                            {
                                                return x.id == e.chat.with;
                                            });
                f != m_friends.friends.end())
            {
                who = f->name;
            }
        }
        lines.push_back({who, e.chat.text, e.chat.outgoing, false});
        if (lines.size() > MAX_CHAT_LINES_PER_FRIEND)
        {
            lines.erase(lines.begin());
        }
        if (!e.chat.outgoing)
        {
            const bool reading = m_ui.FriendsOpen() && m_selectedFriend == e.chat.with;
            if (!reading)
            {
                ++m_friendUnread[e.chat.with];
                m_ui.PushChat("[Friend] " + who + ":", "#7fe0a0", e.chat.text, "#d6f5e0");
                if (!InGame())
                {
                    Notify(ui::MessageKind::INFO, who + " messaged you: open Friends to answer");
                }
            }
        }
        break;
    }
    case Kind::FRIEND_CHAT_REFUSED:
    {
        std::string why = "Not sent";
        if (e.text == "offline")
        {
            why = "Not sent: they're offline";
        }
        else if (e.text == "not_friends")
        {
            why = "Not sent: you aren't friends";
        }
        else if (e.text == "too_fast")
        {
            why = "Not sent: you're sending messages too quickly";
        }
        else if (e.text == "empty")
        {
            why = "Nothing to send";
        }
        else if (e.text == "muted")
        {
            why = "Not sent: the moderators have muted your account";
        }
        m_friendChats[e.chat.with].push_back({"", why, false, true});
        break;
    }
    case Kind::FRIEND_NOTICE:
        m_friendsNote = e.text;
        m_friendsNoteBad = !e.ok;
        if (!m_ui.FriendsOpen())
        {
            ChatNote(e.text);
        }
        break;
    case Kind::SOCIAL:
        m_socialOpen = e.ok;
        TG_INFO("friends socket {}", e.ok ? "open" : "closed");
        if (e.ok)
        {
            m_presenceAt = -1e9; // say where we are again
        }
        break;
    default:
        break;
    }
    RefreshFriends();
}

void Game::HandleFriendAction(const ui::UiAction& a)
{
    using Kind = ui::UiAction::Kind;
    if (a.kind == Kind::OPEN_FRIENDS)
    {
        OpenFriends();
        return;
    }
    if (a.kind == Kind::FRIENDS_CLOSED)
    {
        if (!m_ui.OverlayOpen() && InGame() && !m_options.autopilot)
        {
            SetMouseCaptured(true);
        }
        return;
    }
    if (!m_central || !m_central->SignedIn())
    {
        return;
    }
    switch (a.kind)
    {
    case Kind::FRIEND_ADD:
    {
        const std::string name = game::CleanText(a.name, net::MAX_PLAYER_NAME_LENGTH, net::MAX_PLAYER_NAME_LENGTH);
        if (!name.empty())
        {
            m_central->RequestFriend(name);
        }
        break;
    }
    case Kind::FRIEND_ACCEPT:
        m_central->AcceptFriend(a.accountId);
        break;
    case Kind::FRIEND_DECLINE:
        m_central->RemoveFriendRequest(a.accountId);
        break;
    case Kind::FRIEND_SELECT:
        m_selectedFriend = a.accountId;
        m_friendUnread.erase(a.accountId);
        break;
    case Kind::FRIEND_REMOVE:
        m_central->Unfriend(a.accountId);
        if (m_selectedFriend == a.accountId)
        {
            m_selectedFriend = 0;
        }
        break;
    case Kind::FRIEND_BLOCK:
        m_central->Block(a.accountId);
        if (m_selectedFriend == a.accountId)
        {
            m_selectedFriend = 0;
        }
        break;
    case Kind::FRIEND_UNBLOCK:
        m_central->Unblock(a.accountId);
        break;
    case Kind::FRIEND_SEND:
    {
        const std::string text = game::CleanText(a.text, net::MAX_CHAT_LENGTH, net::MAX_CHAT_BYTES);
        if (text.empty())
        {
            break;
        }
        if (!m_central->SendFriendChat(a.accountId, text))
        {
            m_friendChats[a.accountId].push_back({"", "Not sent: not connected to the account service", false, true});
        }
        break;
    }
    case Kind::FRIEND_APPEAR_OFFLINE:
        m_central->SetAppearOffline(a.flag);
        break;
    default:
        break;
    }
    RefreshFriends();
}

} // namespace tg::client
