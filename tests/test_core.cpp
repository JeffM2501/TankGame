#include "core/BinaryStream.h"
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
    out.writeU8(0xAB);
    out.writeU16(0xBEEF);
    out.writeU32(0xDEADBEEF);
    out.writeU64(0x0123456789ABCDEFull);
    out.writeI32(-123456);
    out.writeI64(std::numeric_limits<std::int64_t>::min());
    out.writeBool(true);
    out.writeF32(3.5f);
    out.writeF64(-0.125);
    out.writeVarU64(0);
    out.writeVarU64(300);
    out.writeVarU64(std::numeric_limits<std::uint64_t>::max());
    out.writeVarI64(-1);
    out.writeVarI64(std::numeric_limits<std::int64_t>::min());
    out.writeString("tank");

    BinaryReader in(out.data());
    CHECK(in.readU8() == 0xAB);
    CHECK(in.readU16() == 0xBEEF);
    CHECK(in.readU32() == 0xDEADBEEF);
    CHECK(in.readU64() == 0x0123456789ABCDEFull);
    CHECK(in.readI32() == -123456);
    CHECK(in.readI64() == std::numeric_limits<std::int64_t>::min());
    CHECK(in.readBool());
    CHECK(in.readF32() == 3.5f);
    CHECK(in.readF64() == -0.125);
    CHECK(in.readVarU64() == 0);
    CHECK(in.readVarU64() == 300);
    CHECK(in.readVarU64() == std::numeric_limits<std::uint64_t>::max());
    CHECK(in.readVarI64() == -1);
    CHECK(in.readVarI64() == std::numeric_limits<std::int64_t>::min());
    CHECK(in.readString() == "tank");
    CHECK(in.ok());
    CHECK(in.atEnd());
}

TEST_CASE("BinaryStream is little-endian")
{
    BinaryWriter out;
    out.writeU32(0x04030201);
    REQUIRE(out.size() == 4);
    CHECK(out.data()[0] == 1);
    CHECK(out.data()[3] == 4);
}

TEST_CASE("BinaryReader fails safely on bad input")
{
    SUBCASE("truncated integer")
    {
        const std::uint8_t bytes[] = {1, 2};
        BinaryReader in(bytes);
        CHECK(in.readU32() == 0);
        CHECK_FALSE(in.ok());
    }
    SUBCASE("string longer than the data")
    {
        BinaryWriter out;
        out.writeVarU64(100);
        BinaryReader in(out.data());
        CHECK(in.readString().empty());
        CHECK_FALSE(in.ok());
    }
    SUBCASE("string longer than the limit")
    {
        BinaryWriter out;
        out.writeString("way too long");
        BinaryReader in(out.data());
        CHECK(in.readString(4).empty());
        CHECK_FALSE(in.ok());
    }
    SUBCASE("overlong varint")
    {
        const std::uint8_t bytes[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01};
        BinaryReader in(bytes);
        in.readVarU64();
        CHECK_FALSE(in.ok());
    }
    SUBCASE("failure is sticky")
    {
        const std::uint8_t bytes[] = {7};
        BinaryReader in(bytes);
        in.readU16();
        CHECK(in.readU8() == 0);
        CHECK_FALSE(in.ok());
    }
}

TEST_CASE("Guid generate, format, parse")
{
    const Guid g = Guid::generate();
    CHECK_FALSE(g.isNull());
    const std::string text = g.toString();
    REQUIRE(text.size() == 36);
    CHECK(text[14] == '4'); // version nibble
    const auto parsed = Guid::parse(text);
    REQUIRE(parsed);
    CHECK(*parsed == g);

    CHECK_FALSE(Guid::parse("not-a-guid"));
    CHECK_FALSE(Guid::parse("0123456789abcdef0123456789abcdef0123"));
    CHECK_FALSE(Guid::parse("01234567-89ab-cdef-0123-456789abcdeg"));

    const auto known = Guid::parse("01234567-89AB-cdef-0123-456789abcdef");
    REQUIRE(known);
    CHECK(known->hi == 0x0123456789abcdefull);
    CHECK(known->lo == 0x0123456789abcdefull);
    CHECK(known->toString() == "01234567-89ab-cdef-0123-456789abcdef");
}

TEST_CASE("Guids are unique and serialize")
{
    std::unordered_set<Guid> seen;
    for (int i = 0; i < 10000; ++i)
        CHECK(seen.insert(Guid::generate()).second);

    const Guid g = Guid::generate();
    BinaryWriter out;
    g.write(out);
    BinaryReader in(out.data());
    CHECK(Guid::read(in) == g);
}

TEST_CASE("BLAKE3 content hash")
{
    // Official BLAKE3 test vector for empty input.
    CHECK(hashBytes({}).toHex() == "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262");

    const auto path = std::filesystem::temp_directory_path() / "tankgame_hash_test.bin";
    const std::uint8_t data[] = {'t', 'a', 'n', 'k'};
    {
        std::ofstream f(path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(data), sizeof(data));
    }
    const auto fromFile = hashFile(path);
    REQUIRE(fromFile);
    CHECK(*fromFile == hashBytes(data));
    std::filesystem::remove(path);

    CHECK_FALSE(hashFile("definitely/does/not/exist.bin"));
}

TEST_CASE("JSON helpers")
{
    const Guid g = Guid::generate();
    Json j = {{"id", g}, {"pos", glm::vec3(1.0f, 2.0f, 3.0f)}, {"hp", 100}};
    CHECK(j["id"].get<Guid>() == g);
    CHECK(j["pos"].get<glm::vec3>() == glm::vec3(1.0f, 2.0f, 3.0f));
    CHECK(jsonGetOr(j, "hp", 0) == 100);
    CHECK(jsonGetOr(j, "missing", 7) == 7);
    CHECK(jsonGetOr(j, "pos", 5) == 5); // wrong type -> fallback

    const auto path = std::filesystem::temp_directory_path() / "tankgame_json_test.json";
    REQUIRE(saveJsonFile(path, j));
    const auto loaded = loadJsonFile(path);
    REQUIRE(loaded);
    CHECK(*loaded == j);

    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f << "// maps may have comments\n{ \"name\": \"test\" /* inline */ }\n";
    }
    const auto commented = loadJsonFile(path);
    REQUIRE(commented);
    CHECK((*commented)["name"] == "test");

    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f << "{ broken";
    }
    std::string error;
    CHECK_FALSE(loadJsonFile(path, &error));
    CHECK_FALSE(error.empty());
    std::filesystem::remove(path);
}

TEST_CASE("FixedTimestep")
{
    FixedTimestep clock(60.0, 4);
    const double step = 1.0 / 60.0;

    CHECK(clock.advance(step * 0.5) == 0);
    CHECK(clock.alpha() == doctest::Approx(0.5));
    CHECK(clock.advance(step * 0.6) == 1);
    CHECK(clock.advance(step * 2.0) == 2);
    CHECK(clock.tickCount() == 3);

    // A long stall is capped and the backlog dropped.
    CHECK(clock.advance(10.0) == 4);
    CHECK(clock.alpha() < 1.0);
    CHECK(clock.advance(-1.0) == 0);
}

TEST_CASE("The worker pool runs every job once, on any number of threads")
{
    for (const std::size_t threads : {std::size_t{0}, std::size_t{1}, std::size_t{3}, std::size_t{8}}) {
        CAPTURE(threads);
        tg::WorkerPool pool(threads);
        CHECK(pool.threadCount() == threads);
        for (const std::size_t count : {std::size_t{0}, std::size_t{1}, std::size_t{2}, std::size_t{5}, std::size_t{64}}) {
            CAPTURE(count);
            // Many runs in a row: a worker late for one run must not take part of the next.
            for (int round = 0; round < 200; ++round) {
                std::vector<std::atomic<int>> calls(count);
                pool.run(count, [&](std::size_t i) { calls[i].fetch_add(1); });
                bool once = true;
                for (auto& c : calls)
                    once = once && c.load() == 1;
                REQUIRE(once);
            }
        }
    }
    // Jobs really do run at the same time when there are workers.
    tg::WorkerPool pool(3);
    std::atomic<int> inside{0}, most{0};
    pool.run(4, [&](std::size_t) {
        const int now = ++inside;
        int seen = most.load();
        while (now > seen && !most.compare_exchange_weak(seen, now)) {
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        --inside;
    });
    CHECK(most.load() > 1);
}
