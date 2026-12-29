// Log files and crash reports: which are kept, how long they grow, and which report is newest.
// (tools/test_crash.py crashes the real programs.)

#include "core/CrashReport.h"
#include "core/Log.h"
#include "core/Paths.h"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace
{

struct Folder
{
    std::filesystem::path dir = std::filesystem::temp_directory_path() / std::filesystem::path(u8"tankgame-lögs-тест");
    Folder()
    {
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
    }
    ~Folder()
    {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    void Make(const std::string& name) const
    {
        std::ofstream(dir / name) << name;
    }
    [[nodiscard]] bool Has(const std::string& name) const
    {
        return std::filesystem::exists(dir / name);
    }
};

std::string Contents(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

} // namespace

TEST_CASE("Old logs go, the newest runs and crashes stay")
{
    const Folder f;
    const std::string others[] = {"settings.json",
                                  "client-notes.log",
                                  "server-20260101-000000-1.log",
                                  "client-20260101-000000-1.zip",
                                  "client-20260101-000000-.log",
                                  "client-2026"};
    for (const auto& name : others)
    {
        f.Make(name);
    }
    for (const char* name :
         {"client-20260101-000000-1.log", "client-20260101-000000-1.crash.txt", "client-20260101-000000-1.dmp",
          "client-20260102-000000-1.log", "client-20260102-000000-1.crash.txt", "client-20260103-000000-1.log",
          "client-20260103-000000-1.1.log", "client-20260104-000000-1.log", "client-20260104-000000-1.1.log"})
    {
        f.Make(name);
    }
    tg::log::DeleteOldRuns(f.dir, "client", 1);

    CHECK(f.Has("client-20260104-000000-1.log")); // the newest run, whole
    CHECK(f.Has("client-20260104-000000-1.1.log"));
    CHECK(f.Has("client-20260102-000000-1.log")); // the newest crash, with its log
    CHECK(f.Has("client-20260102-000000-1.crash.txt"));
    CHECK_FALSE(f.Has("client-20260103-000000-1.log"));
    CHECK_FALSE(f.Has("client-20260103-000000-1.1.log"));
    CHECK_FALSE(f.Has("client-20260101-000000-1.log"));
    CHECK_FALSE(f.Has("client-20260101-000000-1.crash.txt"));
    CHECK_FALSE(f.Has("client-20260101-000000-1.dmp"));
    for (const auto& name : others)
    {
        CHECK_MESSAGE(f.Has(name), name);
    }
    tg::log::DeleteOldRuns(f.dir / "missing", "client", 1); // nothing to do
}

TEST_CASE("The newest crash report is found")
{
    const Folder f;
    CHECK_FALSE(tg::crash::NewestReport(f.dir, "client"));
    CHECK_FALSE(tg::crash::NewestReport(f.dir / "missing", "client"));
    f.Make("client-20260102-000000-1.crash.txt");
    f.Make("client-20260103-000000-1.crash.txt");
    f.Make("client-20260104-000000-1.log");
    f.Make("server-20260105-000000-1.crash.txt");
    const auto newest = tg::crash::NewestReport(f.dir, "client");
    REQUIRE(newest);
    CHECK(tg::PathText(newest->filename()) == "client-20260103-000000-1.crash.txt");
}

TEST_CASE("A long log keeps its newest part and the part before")
{
    const Folder f;
    const auto file = f.dir / "client-20260101-000000-1.log";
    {
        const auto sink = tg::log::MakeFileSink(file, 100);
        REQUIRE(sink);
        spdlog::logger logger("test", sink);
        logger.set_pattern("%v");
        for (int i = 0; i < 100; ++i)
        {
            logger.info("line {:04}", i);
        }
    }
    const std::string now = Contents(file), before = Contents(f.dir / "client-20260101-000000-1.1.log");
    CHECK(now.size() <= 100);
    CHECK(before.size() <= 100);
    CHECK(now.find("line 0099") != std::string::npos);
    CHECK(before.find("line 0099") == std::string::npos);
    CHECK_FALSE(before.empty());
    CHECK(std::distance(std::filesystem::directory_iterator(f.dir), {}) == 2);

    CHECK_FALSE(tg::log::MakeFileSink(f.dir / "missing" / "x.log", 100));
}
