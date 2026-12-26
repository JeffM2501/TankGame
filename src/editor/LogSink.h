#pragma once

// Keeps the latest log lines for the editor's log panel (logging can happen
// on any thread).

#include <spdlog/sinks/base_sink.h>

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace tg::editor
{

struct LogLine
{
    std::string text;
    std::string level;             // info, warn, error
    std::string source = "editor"; // editor, server or client (the play-test's)
};

class LogSink final : public spdlog::sinks::base_sink<std::mutex>
{
public:
    inline static constexpr std::size_t MAX_LINES = 2000;

    // A line from somewhere else: the play-test server or client.
    void Add(LogLine line);

    // The lines, and a number that changes whenever they do.
    std::vector<LogLine> Lines(std::uint64_t* serial);
    [[nodiscard]] std::uint64_t Serial();

protected:
    void sink_it_(const spdlog::details::log_msg& msg) override;
    void flush_() override
    {
    }

private:
    std::mutex m_linesMutex;
    std::deque<LogLine> m_lines;
    std::uint64_t m_serial = 0;
};

} // namespace tg::editor
