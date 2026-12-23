#pragma once

// Keeps the latest log lines for the editor's log panel (logging can happen
// on any thread).

#include "editor/EditorUi.h"

#include <spdlog/sinks/base_sink.h>

#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

namespace tg::editor {

class LogSink final : public spdlog::sinks::base_sink<std::mutex> {
public:
    inline static constexpr std::size_t kMaxLines = 200;

    // The lines, and a number that changes whenever they do.
    std::vector<LogLine> lines(std::uint64_t* serial);
    [[nodiscard]] std::uint64_t serial();

protected:
    void sink_it_(const spdlog::details::log_msg& msg) override;
    void flush_() override {}

private:
    std::mutex m_linesMutex;
    std::deque<LogLine> m_lines;
    std::uint64_t m_serial = 0;
};

} // namespace tg::editor
