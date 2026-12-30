#include "online/CentralClient.h"

#include "online/CentralReplies.h"

#include <nlohmann/json.hpp>

#include <tuple>
#include <utility>

// What both versions of the client share: the calls the game makes, handed to
// Post(). Doing them is the business of CentralWorker.cpp on desktop, and of
// web/CentralClientWeb.cpp in a browser.

namespace tg::online
{

const ListedServer* QuickplayServer(const std::vector<ListedServer>& servers)
{
    const auto rank = [](const ListedServer& s)
    {
        return std::tuple(s.maxPlayers == 0 || s.players < s.maxPlayers, s.official, s.players);
    };
    const ListedServer* best = nullptr;
    for (const ListedServer& s : servers)
    {
        if (s.withService && (!best || rank(s) > rank(*best)))
        {
            best = &s;
        }
    }
    return best;
}

void CentralClient::Emit(CentralEvent event)
{
    const std::lock_guard lock(m_mutex);
    m_events.push_back(std::move(event));
}

void CentralClient::Start()
{
    Post(
        [this]
        {
            DoProviders();
            DoResume();
        });
}

void CentralClient::SignIn(const std::string& provider)
{
    m_cancel = false;
    Post(
        [this, provider]
        {
            DoSignIn(provider);
        });
}

void CentralClient::ListServers()
{
    Post(
        [this]
        {
            DoListServers();
        });
}

void CentralClient::Join(std::int64_t serverId, const net::PublicKey& connectionKey)
{
    Post(
        [this, serverId, connectionKey]
        {
            DoJoin(serverId, {}, connectionKey);
        });
}

void CentralClient::Join(const std::string& address, const net::PublicKey& connectionKey)
{
    Post(
        [this, address, connectionKey]
        {
            DoJoin(0, address, connectionKey);
        });
}

void CentralClient::ClaimServer(const std::string& code)
{
    Post(
        [this, code]
        {
            DoClaim(code);
        });
}

void CentralClient::RefreshFriends()
{
    Post(
        [this]
        {
            DoFriends();
        });
}

void CentralClient::RequestFriend(const std::string& name)
{
    Post(
        [this, name]
        {
            DoFriendAction("POST", "/friends/requests", nlohmann::json{{"name", name}}.dump(),
                           "Friend request sent to " + name);
        });
}

void CentralClient::AcceptFriend(std::int64_t id)
{
    Post(
        [this, id]
        {
            DoFriendAction("POST", "/friends/accept", nlohmann::json{{"account_id", id}}.dump(), "");
        });
}

void CentralClient::RemoveFriendRequest(std::int64_t id)
{
    Post(
        [this, id]
        {
            DoFriendAction("DELETE", "/friends/requests/" + std::to_string(id), "", "");
        });
}

void CentralClient::Unfriend(std::int64_t id)
{
    Post(
        [this, id]
        {
            DoFriendAction("DELETE", "/friends/" + std::to_string(id), "", "");
        });
}

void CentralClient::Block(const std::string& name)
{
    Post(
        [this, name]
        {
            DoFriendAction("POST", "/blocks", nlohmann::json{{"name", name}}.dump(), "Blocked " + name);
        });
}

void CentralClient::Block(std::int64_t id)
{
    Post(
        [this, id]
        {
            DoFriendAction("POST", "/blocks", nlohmann::json{{"account_id", id}}.dump(), "");
        });
}

void CentralClient::Unblock(std::int64_t id)
{
    Post(
        [this, id]
        {
            DoFriendAction("DELETE", "/blocks/" + std::to_string(id), "", "");
        });
}

void CentralClient::SetAppearOffline(bool value)
{
    Post(
        [this, value]
        {
            DoFriendAction("PUT", "/me/presence", nlohmann::json{{"appear_offline", value}}.dump(),
                           value ? "Friends now see you as offline" : "Friends can see you again");
        });
}

void CentralClient::CancelSignIn()
{
    m_cancel = true;
}

void CentralClient::SignOut()
{
    m_cancel = true; // a sign-in still waiting stops
    Post(
        [this]
        {
            DoSignOut();
        });
}

void CentralClient::FetchStats(const std::string& season)
{
    Post(
        [this, season]
        {
            DoStats(season);
        });
}

void CentralClient::OnSocialMessage(const std::string& text)
{
    bool listsChanged = false;
    if (auto event = SocialEvent(text, &listsChanged))
    {
        Emit(std::move(*event));
    }
    if (listsChanged)
    {
        Post(
            [this]
            {
                DoFriends();
            });
    }
}

} // namespace tg::online
