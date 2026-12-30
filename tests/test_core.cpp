#include "core/BinaryStream.h"
#include "core/DataFiles.h"
#include "core/FixedTimestep.h"
#include "core/Guid.h"
#include "core/Hash.h"
#include "core/Json.h"
#include "core/WorkerPool.h"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <thread>
#include <unordered_set>

using namespace tg;

TEST_CASE("BinaryStream round-trips every type")
{
    BinaryWriter out;
    out.WriteU8(0xAB);
    out.WriteU16(0xBEEF);
    out.WriteU32(0xDEADBEEF);
    out.WriteU64(0x0123456789ABCDEFull);
    out.WriteI32(-123456);
    out.WriteI64(std::numeric_limits<std::int64_t>::min());
    out.WriteBool(true);
    out.WriteF32(3.5f);
    out.WriteF64(-0.125);
    out.WriteVarU64(0);
    out.WriteVarU64(300);
    out.WriteVarU64(std::numeric_limits<std::uint64_t>::max());
    out.WriteVarI64(-1);
    out.WriteVarI64(std::numeric_limits<std::int64_t>::min());
    out.WriteString("tank");

    BinaryReader in(out.GetData());
    CHECK(in.ReadU8() == 0xAB);
    CHECK(in.ReadU16() == 0xBEEF);
    CHECK(in.ReadU32() == 0xDEADBEEF);
    CHECK(in.ReadU64() == 0x0123456789ABCDEFull);
    CHECK(in.ReadI32() == -123456);
    CHECK(in.ReadI64() == std::numeric_limits<std::int64_t>::min());
    CHECK(in.ReadBool());
    CHECK(in.ReadF32() == 3.5f);
    CHECK(in.ReadF64() == -0.125);
    CHECK(in.ReadVarU64() == 0);
    CHECK(in.ReadVarU64() == 300);
    CHECK(in.ReadVarU64() == std::numeric_limits<std::uint64_t>::max());
    CHECK(in.ReadVarI64() == -1);
    CHECK(in.ReadVarI64() == std::numeric_limits<std::int64_t>::min());
    CHECK(in.ReadString() == "tank");
    CHECK(in.Ok());
    CHECK(in.AtEnd());
}

TEST_CASE("BinaryStream is little-endian")
{
    BinaryWriter out;
    out.WriteU32(0x04030201);
    REQUIRE(out.Size() == 4);
    CHECK(out.GetData()[0] == 1);
    CHECK(out.GetData()[3] == 4);
}

TEST_CASE("BinaryReader fails safely on bad input")
{
    SUBCASE("truncated integer")
    {
        const std::uint8_t bytes[] = {1, 2};
        BinaryReader in(bytes);
        CHECK(in.ReadU32() == 0);
        CHECK_FALSE(in.Ok());
    }
    SUBCASE("string longer than the data")
    {
        BinaryWriter out;
        out.WriteVarU64(100);
        BinaryReader in(out.GetData());
        CHECK(in.ReadString().empty());
        CHECK_FALSE(in.Ok());
    }
    SUBCASE("string longer than the limit")
    {
        BinaryWriter out;
        out.WriteString("way too long");
        BinaryReader in(out.GetData());
        CHECK(in.ReadString(4).empty());
        CHECK_FALSE(in.Ok());
    }
    SUBCASE("overlong varint")
    {
        const std::uint8_t bytes[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01};
        BinaryReader in(bytes);
        in.ReadVarU64();
        CHECK_FALSE(in.Ok());
    }
    SUBCASE("failure is sticky")
    {
        const std::uint8_t bytes[] = {7};
        BinaryReader in(bytes);
        in.ReadU16();
        CHECK(in.ReadU8() == 0);
        CHECK_FALSE(in.Ok());
    }
}

TEST_CASE("Guid generate, format, parse")
{
    const Guid g = Guid::Generate();
    CHECK_FALSE(g.IsNull());
    const std::string text = g.ToString();
    REQUIRE(text.size() == 36);
    CHECK(text[14] == '4'); // version nibble
    const auto parsed = Guid::Parse(text);
    REQUIRE(parsed);
    CHECK(*parsed == g);

    CHECK_FALSE(Guid::Parse("not-a-guid"));
    CHECK_FALSE(Guid::Parse("0123456789abcdef0123456789abcdef0123"));
    CHECK_FALSE(Guid::Parse("01234567-89ab-cdef-0123-456789abcdeg"));

    const auto known = Guid::Parse("01234567-89AB-cdef-0123-456789abcdef");
    REQUIRE(known);
    CHECK(known->hi == 0x0123456789abcdefull);
    CHECK(known->lo == 0x0123456789abcdefull);
    CHECK(known->ToString() == "01234567-89ab-cdef-0123-456789abcdef");
}

TEST_CASE("Guids are unique and serialize")
{
    std::unordered_set<Guid> seen;
    for (int i = 0; i < 10000; ++i)
    {
        CHECK(seen.insert(Guid::Generate()).second);
    }

    const Guid g = Guid::Generate();
    BinaryWriter out;
    g.Write(out);
    BinaryReader in(out.GetData());
    CHECK(Guid::Read(in) == g);
}

TEST_CASE("BLAKE3 content hash")
{
    // Official BLAKE3 test vector for empty input.
    CHECK(HashBytes({}).ToHex() == "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262");

    const auto path = std::filesystem::temp_directory_path() / "tankgame_hash_test.bin";
    const std::uint8_t data[] = {'t', 'a', 'n', 'k'};
    {
        std::ofstream f(path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(data), sizeof(data));
    }
    const auto fromFile = HashFile(path);
    REQUIRE(fromFile);
    CHECK(*fromFile == HashBytes(data));
    std::filesystem::remove(path);

    CHECK_FALSE(HashFile("definitely/does/not/exist.bin"));
}

TEST_CASE("JSON helpers")
{
    const Guid g = Guid::Generate();
    Json j = {{"id", g}, {"pos", glm::vec3(1.0f, 2.0f, 3.0f)}, {"hp", 100}};
    CHECK(j["id"].get<Guid>() == g);
    CHECK(j["pos"].get<glm::vec3>() == glm::vec3(1.0f, 2.0f, 3.0f));
    CHECK(JsonGetOr(j, "hp", 0) == 100);
    CHECK(JsonGetOr(j, "missing", 7) == 7);
    CHECK(JsonGetOr(j, "pos", 5) == 5); // wrong type -> fallback

    const auto path = std::filesystem::temp_directory_path() / "tankgame_json_test.json";
    REQUIRE(SaveJsonFile(path, j));
    const auto loaded = LoadJsonFile(path);
    REQUIRE(loaded);
    CHECK(*loaded == j);

    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f << "// maps may have comments\n{ \"name\": \"test\" /* inline */ }\n";
    }
    const auto commented = LoadJsonFile(path);
    REQUIRE(commented);
    CHECK((*commented)["name"] == "test");

    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f << "{ broken";
    }
    std::string error;
    CHECK_FALSE(LoadJsonFile(path, &error));
    CHECK_FALSE(error.empty());
    std::filesystem::remove(path);
}

TEST_CASE("Data files that aren't on disk are fetched once, and only by those who ask")
{
    static std::filesystem::path wanted;
    static int fetched = 0;
    wanted = std::filesystem::temp_directory_path() / "tankgame_test_fetched.txt";
    std::filesystem::remove(wanted);
    CHECK_FALSE(DataFileExists(wanted));
    NeedDataFile(wanted); // nothing to fetch it with
    CHECK_FALSE(HashFile(wanted));

    SetDataFileSource({[](const std::filesystem::path& file) { return file == wanted; },
                       [](const std::filesystem::path& file)
                       {
                           ++fetched;
                           std::ofstream(file) << "here";
                       }});
    CHECK(DataFileExists(wanted));
    CHECK_FALSE(DataFileExists(wanted.string() + ".other"));
    CHECK(fetched == 0);
    CHECK(HashFile(wanted));
    NeedDataFile(wanted);
    NeedDataFile(wanted.string() + ".other");
    CHECK(fetched == 1);
    SetDataFileSource({});
    std::filesystem::remove(wanted);
}

TEST_CASE("FixedTimestep")
{
    FixedTimestep clock(60.0, 4);
    const double step = 1.0 / 60.0;

    CHECK(clock.Advance(step * 0.5) == 0);
    CHECK(clock.Alpha() == doctest::Approx(0.5));
    CHECK(clock.Advance(step * 0.6) == 1);
    CHECK(clock.Advance(step * 2.0) == 2);
    CHECK(clock.TickCount() == 3);

    // A long stall is capped and the backlog dropped.
    CHECK(clock.Advance(10.0) == 4);
    CHECK(clock.Alpha() < 1.0);
    CHECK(clock.Advance(-1.0) == 0);
}

TEST_CASE("The worker pool runs every job once, on any number of threads")
{
    for (const std::size_t threads : {std::size_t{0}, std::size_t{1}, std::size_t{3}, std::size_t{8}})
    {
        CAPTURE(threads);
        tg::WorkerPool pool(threads);
        CHECK(pool.ThreadCount() == threads);
        for (const std::size_t count :
             {std::size_t{0}, std::size_t{1}, std::size_t{2}, std::size_t{5}, std::size_t{64}})
        {
            CAPTURE(count);
            // Many runs in a row: a worker late for one run must not take part of the next.
            for (int round = 0; round < 200; ++round)
            {
                std::vector<std::atomic<int>> calls(count);
                pool.Run(count,
                         [&](std::size_t i)
                         {
                             calls[i].fetch_add(1);
                         });
                bool once = true;
                for (auto& c : calls)
                {
                    once = once && c.load() == 1;
                }
                REQUIRE(once);
            }
        }
    }
    // Jobs really do run at the same time when there are workers.
    tg::WorkerPool pool(3);
    std::atomic<int> inside{0}, most{0};
    pool.Run(4,
             [&](std::size_t)
             {
                 const int now = ++inside;
                 int seen = most.load();
                 while (now > seen && !most.compare_exchange_weak(seen, now))
                 {
                 }
                 std::this_thread::sleep_for(std::chrono::milliseconds(20));
                 --inside;
             });
    CHECK(most.load() > 1);
}
