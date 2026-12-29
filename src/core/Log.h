#pragma once

#include <spdlog/spdlog.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string_view>

namespace tg::log
{

// Each run of a program has its own files in the log folder, named for the
// program, when it started and its process: client-20261227-141252-1234.log,
// and beside it .1.log (the older part of a long log) and, after a crash,
// .crash.txt and .dmp (core/CrashReport.h).
inline constexpr std::size_t KEPT_RUNS = 10;                      // of each program, and as many that crashed
inline constexpr std::uintmax_t MAX_LOG_BYTES = 10 * 1024 * 1024; // then the file moves to .1.log

// Sets up the default logger (colored console, and a file), named after the
// application, and has crashes reported beside the file. Without a folder
// that can be written, the console alone. An empty `dir` is DefaultDir().
void Init(std::string_view appName, bool verbose = false, std::filesystem::path dir = {});

// $TANKGAME_LOGS if set, otherwise "logs" in the player's data folder, with the settings.
[[nodiscard]] std::filesystem::path DefaultDir();

// This run's log file; empty when there is none.
[[nodiscard]] const std::filesystem::path& File();

// The console alone, for players' chat: the server shows it but doesn't keep it.
[[nodiscard]] spdlog::logger& Console();

// Deletes an application's older runs from a log folder, all but the newest
// `keep` and the newest `keep` that crashed. Other files are left alone.
void DeleteOldRuns(const std::filesystem::path& dir, std::string_view appName, std::size_t keep);

// A file sink that keeps at most two files of maxBytes: `file`, and the part before it in .1.log.
[[nodiscard]] spdlog::sink_ptr MakeFileSink(const std::filesystem::path& file, std::uintmax_t maxBytes);

} // namespace tg::log

#define TG_TRACE(...) ::spdlog::trace(__VA_ARGS__)
#define TG_DEBUG(...) ::spdlog::debug(__VA_ARGS__)
#define TG_INFO(...) ::spdlog::info(__VA_ARGS__)
#define TG_WARN(...) ::spdlog::warn(__VA_ARGS__)
#define TG_ERROR(...) ::spdlog::error(__VA_ARGS__)
#define TG_CONSOLE(...) ::tg::log::Console().info(__VA_ARGS__)
