#include "editor/LogSink.h"

#include <ctime>
#include <format>

namespace tg::editor
{

void LogSink::sink_it_(const spdlog::details::log_msg& msg)
{
    if (msg.level < spdlog::level::info)
    {
        return;
    }
    LogLine line;
    const std::time_t t = std::chrono::system_clock::to_time_t(msg.time);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &t);
#else
    localtime_r(&t, &local);
#endif
    line.text = std::format("{:02}:{:02}:{:02}  {}", local.tm_hour, local.tm_min, local.tm_sec,
                            std::string_view(msg.payload.data(), msg.payload.size()));
    line.level = msg.level >= spdlog::level::err ? "error" : msg.level == spdlog::level::warn ? "warn" : "info";
    Add(std::move(line));
}

void LogSink::Add(LogLine line)
{
    std::lock_guard lock(m_linesMutex);
    m_lines.push_back(std::move(line));
    if (m_lines.size() > MAX_LINES)
    {
        m_lines.pop_front();
    }
    ++m_serial;
}

std::vector<LogLine> LogSink::Lines(std::uint64_t* serial)
{
    std::lock_guard lock(m_linesMutex);
    if (serial)
    {
        *serial = m_serial;
    }
    return {m_lines.begin(), m_lines.end()};
}

std::uint64_t LogSink::Serial()
{
    std::lock_guard lock(m_linesMutex);
    return m_serial;
}

} // namespace tg::editor
