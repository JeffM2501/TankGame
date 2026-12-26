// Stats and leaderboards (Phase 9 milestone 6): the stats window, filled
// from the account service's season stats, leaderboard and season list.

#include "client/Game.h"

#include "core/Log.h"

#include <chrono>
#include <format>

namespace tg::client
{

namespace
{

int TierNumber(const std::string& tier)
{
    static constexpr const char* TIERS[] = {"unranked", "bronze", "silver", "gold", "platinum", "diamond"};
    for (int i = 0; i < 6; ++i)
    {
        if (tier == TIERS[i])
        {
            return i;
        }
    }
    return 0;
}

// "1 January 2027"
std::string DayOf(long long unixSeconds)
{
    static constexpr const char* MONTHS[] = {"January", "February", "March",     "April",   "May",      "June",
                                             "July",    "August",   "September", "October", "November", "December"};
    const std::chrono::sys_days day =
        std::chrono::floor<std::chrono::days>(std::chrono::sys_seconds{std::chrono::seconds{unixSeconds}});
    const std::chrono::year_month_day ymd{day};
    return std::format("{} {} {}", static_cast<unsigned>(ymd.day()), MONTHS[static_cast<unsigned>(ymd.month()) - 1],
                       static_cast<int>(ymd.year()));
}

std::string PlayTime(int minutes)
{
    return minutes < 60 ? std::format("{} min", minutes) : std::format("{} h {} min", minutes / 60, minutes % 60);
}

} // namespace

void Game::RefreshStats()
{
    ui::StatsState s;
    s.loading = m_statsLoading;
    s.note = m_statsNote;
    s.noteBad = !m_statsNote.empty();
    if (m_stats)
    {
        const online::StatsView& v = *m_stats;
        s.seasons = v.seasons;
        s.season = v.season;
        s.seasonInfo = v.season == v.current
                           ? std::format("This season ends {}. {} ranked player{}.", DayOf(v.currentEnds), v.ranked,
                                         v.ranked == 1 ? "" : "s")
                           : std::format("A past season. {} ranked player{}.", v.ranked, v.ranked == 1 ? "" : "s");
        if (const auto& me = v.mine)
        {
            s.hasMine = true;
            s.tier = TierNumber(me->tier);
            s.headline = std::format("Rating {} (best {})", me->rating, me->peak);
            s.mine.push_back({"Place", me->place ? std::format("#{} of {}", *me->place, v.ranked) : "-"});
            s.mine.push_back({"Matches", std::to_string(me->matches)});
            s.mine.push_back({"Won / lost / drawn", std::format("{} / {} / {}", me->wins, me->losses, me->draws)});
            s.mine.push_back({"Kills / deaths",
                              std::format("{} / {} ({:.2f})", me->kills, me->deaths,
                                          me->deaths ? static_cast<double>(me->kills) / me->deaths : me->kills * 1.0)});
            s.mine.push_back({"Flag captures", std::to_string(me->captures)});
            s.mine.push_back({"Score", std::to_string(me->score)});
            s.mine.push_back({"Time played", PlayTime(me->minutes)});
            s.placement =
                me->placementLeft > 0
                    ? std::format("Ranked after {} more match{}", me->placementLeft, me->placementLeft == 1 ? "" : "es")
                    : "Win against strong players to climb; any one server counts fully for 200 points";
        }
        for (const online::LeaderRow& r : v.leaders)
        {
            s.leaders.push_back({r.place, r.name, TierNumber(r.tier), r.rating, r.matches, r.wins,
                                 m_accountId != 0 && r.id == m_accountId});
        }
    }
    m_ui.SetStats(s);
}

void Game::OnStatsEvent(const online::CentralEvent& e)
{
    m_statsLoading = false;
    if (e.kind == online::CentralEvent::Kind::STATS)
    {
        m_stats = e.stats;
        m_statsNote.clear();
    }
    else
    {
        m_statsNote = e.text;
        TG_WARN("stats: {}", e.text);
    }
    RefreshStats();
}

void Game::HandleStatsAction(const ui::UiAction& a)
{
    using Kind = ui::UiAction::Kind;
    switch (a.kind)
    {
    case Kind::OPEN_STATS:
        if (!m_central)
        {
            return;
        }
        m_statsLoading = true;
        m_central->FetchStats(m_statsSeason);
        RefreshStats();
        m_ui.ShowStats();
        SetMouseCaptured(false);
        break;
    case Kind::STATS_SEASON:
        if (!m_central)
        {
            return;
        }
        m_statsSeason = a.text;
        m_statsLoading = true;
        m_central->FetchStats(m_statsSeason);
        RefreshStats();
        break;
    case Kind::STATS_CLOSED:
        if (!m_ui.OverlayOpen() && InGame() && !m_options.autopilot)
        {
            SetMouseCaptured(true);
        }
        break;
    default:
        break;
    }
}

} // namespace tg::client
