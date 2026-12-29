#pragma once

// What a program leaves behind when it crashes: a text report (what went
// wrong and the call stack) beside its log and, on Windows, a minidump that a
// debugger opens with the build's .pdb files. On Linux the usual core dump
// still follows. Nothing is sent anywhere.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace tg::crash
{

inline constexpr const char* REPORT_SUFFIX = ".crash.txt";
inline constexpr const char* DUMP_SUFFIX = ".dmp";

// From now on a crash writes `base` + REPORT_SUFFIX (and DUMP_SUFFIX).
// `heading` starts the report: the program, its version and build. Once a
// program, early, from the main thread.
void Install(const std::filesystem::path& base, std::string_view heading);

// The newest report `appName` left in a log folder.
[[nodiscard]] std::optional<std::filesystem::path> NewestReport(const std::filesystem::path& dir,
                                                                std::string_view appName);

// Crashes, to check that reports work (--test-crash KIND): access, throw,
// abort, overflow (the stack) or thread (an exception off the main thread).
// Returns only for a kind it doesn't know.
void OnPurpose(std::string_view kind);

} // namespace tg::crash
