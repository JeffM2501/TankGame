#include "game/Moderation.h"

#include <nlohmann/json.hpp>

#include <charconv>
#include <format>

namespace tg::game
{

std::string DescribeUntil(const Sanction& s, std::int64_t now)
{
    if (s.until == 0)
    {
        return "until it is lifted";
    }
    const std::int64_t left = std::max<std::int64_t>(s.until - now, 1);
    const auto plural = [](std::int64_t n, const char* unit)
    {
        return std::format("for {} more {}{}", n, unit, n == 1 ? "" : "s");
    };
    if (left < 3600)
    {
        return plural((left + 59) / 60, "minute");
    }
    if (left < 2 * 86400)
    {
        return plural((left + 3599) / 3600, "hour");
    }
    return plural((left + 86399) / 86400, "day");
}

std::string PlayerReportJson(const PlayerReport& report)
{
    nlohmann::json chat = nlohmann::json::array();
    for (const SeenLine& line : report.chat)
    {
        chat.push_back({{"at", line.at},
                        {"from", line.fromAccount},
                        {"name", line.name},
                        {"channel", line.channel},
                        {"text", line.text}});
    }
    nlohmann::json body = {{"reporter", report.reporter},
                           {"reported", report.reported},
                           {"category", net::ReportCategoryId(report.category)},
                           {"chat", std::move(chat)}};
    if (!report.details.empty())
    {
        body["details"] = report.details;
    }
    // Replace bad UTF-8 rather than throw (the text was cleaned, but be safe).
    return body.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

namespace
{
std::optional<Sanction> ReadSanction(const nlohmann::json& entry, const char* kind)
{
    if (!entry.contains(kind) || !entry[kind].is_object())
    {
        return std::nullopt;
    }
    const auto& s = entry[kind];
    Sanction out;
    if (s.contains("reason") && s["reason"].is_string())
    {
        out.reason = s["reason"].get<std::string>();
    }
    if (s.contains("until") && s["until"].is_number_integer())
    {
        out.until = s["until"].get<std::int64_t>();
    }
    return out;
}
} // namespace

SanctionMap ParseSanctions(const std::string& sanctionsJson)
{
    SanctionMap out;
    const auto json = nlohmann::json::parse(sanctionsJson, nullptr, false);
    if (!json.is_object())
    {
        return out;
    }
    for (const auto& [id, entry] : json.items())
    {
        std::int64_t account = 0;
        const auto parsed = std::from_chars(id.data(), id.data() + id.size(), account);
        if (parsed.ec != std::errc{} || parsed.ptr != id.data() + id.size() || !entry.is_object())
        {
            continue;
        }
        AccountSanctions s{ReadSanction(entry, "ban"), ReadSanction(entry, "mute")};
        if (s.ban || s.mute)
        {
            out[account] = std::move(s);
        }
    }
    return out;
}

} // namespace tg::game
