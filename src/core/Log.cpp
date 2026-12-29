#include "core/Log.h"

#include "core/CrashReport.h"
#include "core/Paths.h"
#include "core/Version.h"

#include <spdlog/sinks/base_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace tg::log
{

namespace
{

std::filesystem::path g_file;
std::shared_ptr<spdlog::logger> g_console;

// spdlog's own file sinks take narrow names, which can't spell every Windows user's folder.
class FileSink final : public spdlog::sinks::base_sink<std::mutex>
{
public:
    FileSink(std::filesystem::path file, std::uintmax_t maxBytes) : m_file(std::move(file)), m_maxBytes(maxBytes)
    {
        m_out.open(m_file, std::ios::binary | std::ios::trunc);
    }
    [[nodiscard]] bool Ok() const
    {
        return m_out.is_open();
    }

protected:
    void sink_it_(const spdlog::details::log_msg& msg) override
    {
        spdlog::memory_buf_t text;
        formatter_->format(msg, text);
        if (m_bytes > 0 && m_bytes + text.size() > m_maxBytes)
        {
            m_out.close();
            auto older = m_file;
            older.replace_extension(".1.log");
            std::error_code ec;
            std::filesystem::rename(m_file, older, ec); // replaces the one before
            m_out.clear();
            m_out.open(m_file, std::ios::binary | std::ios::trunc);
            m_bytes = 0;
        }
        m_out.write(text.data(), static_cast<std::streamsize>(text.size()));
        m_bytes += text.size();
    }
    void flush_() override
    {
        m_out.flush();
    }

private:
    std::filesystem::path m_file;
    std::uintmax_t m_maxBytes;
    std::uintmax_t m_bytes = 0;
    std::ofstream m_out;
};

std::string RunName(std::string_view appName)
{
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
    const int process = _getpid();
#else
    localtime_r(&now, &local);
    const int process = ::getpid();
#endif
    return std::format("{}-{:04}{:02}{:02}-{:02}{:02}{:02}-{}", appName, local.tm_year + 1900, local.tm_mon + 1,
                       local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec, process);
}

// The run a file belongs to, "client-20261227-141252-1234"; empty if it isn't one of appName's.
std::string RunOf(const std::string& name, std::string_view appName)
{
    constexpr std::string_view SHAPE = "-########-######-";
    if (!name.starts_with(appName) || name.size() < appName.size() + SHAPE.size())
    {
        return {};
    }
    std::size_t at = appName.size();
    const auto digit = [](char c)
    {
        return c >= '0' && c <= '9';
    };
    for (const char want : SHAPE)
    {
        if (want == '#' ? !digit(name[at]) : name[at] != want)
        {
            return {};
        }
        ++at;
    }
    const std::size_t process = at;
    while (at < name.size() && digit(name[at]))
    {
        ++at;
    }
    const std::string_view rest = std::string_view(name).substr(at);
    if (at == process ||
        (rest != ".log" && rest != ".1.log" && rest != crash::REPORT_SUFFIX && rest != crash::DUMP_SUFFIX))
    {
        return {};
    }
    return name.substr(0, at);
}

// The commit a package was built from (its VERSION.txt).
std::string PackageCommit()
{
    std::ifstream in(ExecutableDir() / "VERSION.txt");
    for (std::string line; std::getline(in, line);)
    {
        if (line.starts_with("commit: "))
        {
            return ", commit " + line.substr(8);
        }
    }
    return {};
}

} // namespace

std::filesystem::path DefaultDir()
{
    if (const char* env = std::getenv("TANKGAME_LOGS"); env && *env)
    {
        return env;
    }
    const auto data = UserDataDir();
    return (data ? *data : std::filesystem::current_path()) / "logs";
}

spdlog::logger& Console()
{
    return g_console ? *g_console : *spdlog::default_logger_raw();
}

const std::filesystem::path& File()
{
    return g_file;
}

spdlog::sink_ptr MakeFileSink(const std::filesystem::path& file, std::uintmax_t maxBytes)
{
    auto sink = std::make_shared<FileSink>(file, maxBytes);
    return sink->Ok() ? sink : nullptr;
}

void DeleteOldRuns(const std::filesystem::path& dir, std::string_view appName, std::size_t keep)
{
    std::map<std::string, std::vector<std::filesystem::path>, std::greater<>> runs; // newest first
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    {
        const auto u8 = it->path().filename().u8string();
        if (const std::string run = RunOf(std::string(u8.begin(), u8.end()), appName); !run.empty())
        {
            runs[run].push_back(it->path());
        }
    }
    std::size_t seen = 0, crashed = 0;
    for (const auto& [run, files] : runs)
    {
        const bool crash = std::any_of(files.begin(), files.end(),
                                       [](const std::filesystem::path& f)
                                       {
                                           return f.extension() == ".txt" || f.extension() == crash::DUMP_SUFFIX;
                                       });
        const bool recent = seen++ < keep;
        const bool recentCrash = crash && crashed++ < keep;
        if (!recent && !recentCrash)
        {
            for (const auto& f : files)
            {
                std::filesystem::remove(f, ec); // one a running program has open stays
            }
        }
    }
}

void Init(std::string_view appName, bool verbose, std::filesystem::path dir)
{
    auto logger = spdlog::stdout_color_mt(std::string(appName));
    spdlog::set_default_logger(logger);
    g_console = std::make_shared<spdlog::logger>(std::string(appName), logger->sinks().front());

    if (dir.empty())
    {
        dir = DefaultDir();
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    dir = std::filesystem::absolute(dir, ec);
    DeleteOldRuns(dir, appName, KEPT_RUNS - 1); // and this one
    const std::string run = RunName(appName);
    const auto file = dir / (run + ".log");
    const auto sink = MakeFileSink(file, MAX_LOG_BYTES);
    if (sink)
    {
        logger->sinks().push_back(sink);
        g_file = file;
    }
    spdlog::set_pattern("[%H:%M:%S.%e] [%n] [%^%l%$] %v");
    if (sink)
    {
        sink->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] %v");
    }
    spdlog::set_level(verbose ? spdlog::level::debug : spdlog::level::info);
    logger->flush_on(verbose ? spdlog::level::debug : spdlog::level::info); // so a crash loses nothing

    const std::string build = PackageCommit();
#ifdef TG_DEBUG_BUILD
    constexpr const char* CONFIG = "debug";
#else
    constexpr const char* CONFIG = "release";
#endif
    const std::string heading = std::format("{} {} {} ({}{})", GAME_NAME, appName, VERSION_STRING, CONFIG, build);
    if (!sink)
    {
        TG_WARN("no log file: can't write in {}", PathText(dir));
        return;
    }
    crash::Install(dir / run, heading);
    // The console has the program's own first line; the file starts with the build.
    TG_INFO("log file: {}{}", PathText(file), build);
}

} // namespace tg::log
