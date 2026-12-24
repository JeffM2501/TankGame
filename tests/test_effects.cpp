// Frame effects (Phase 11 milestone 4): the presets' switches, the capped
// light and decal pools, choosing the lights a frame shades, and a busy
// battle's load on them.
//
// The GPU side (the passes' cost on a real card) can't be measured without a
// window; this checks what bounds it: however much is fired, the shader gets
// at most kMaxFrameLights lights and one instanced draw of at most
// kMaxFrameDecals decals, and the CPU work per frame stays small.

#include "render/Effects.h"

#include <doctest/doctest.h>

#include <glm/geometric.hpp>

#include <chrono>
#include <cmath>
#include <vector>

using namespace tg::render;

TEST_CASE("Effect presets and switches")
{
    const EffectSettings low = effectsFor(Quality::Low), medium = effectsFor(Quality::Medium),
                         high = effectsFor(Quality::High);
    CHECK((low.fxaa && low.decals && !low.bloom && !low.ssao && !low.lights));
    CHECK((medium.fxaa && medium.decals && medium.bloom && medium.lights && !medium.ssao));
    CHECK(high == EffectSettings{true, true, true, true, true});

    EffectSettings e = low;
    for (const std::string_view name : kEffectNames) {
        bool* flag = effectSwitch(e, name);
        REQUIRE(flag != nullptr);
        *flag = true;
    }
    CHECK(e == high); // every name reaches its own switch
    CHECK(effectSwitch(e, "motion_blur") == nullptr);
}

TEST_CASE("Light pool: lights fade, go out and stay capped")
{
    LightPool pool(4);
    pool.add({0, 1, 0}, {10, 5, 2}, 6.0f, 1.0f);
    std::vector<PointLight> lights;
    pool.collect(lights);
    REQUIRE(lights.size() == 1);
    CHECK(lights[0].color.r == doctest::Approx(10.0f)); // full at the start
    pool.update(0.5f);
    lights.clear();
    pool.collect(lights);
    REQUIRE(lights.size() == 1);
    CHECK(lights[0].color.r < 10.0f); // dimming
    CHECK(lights[0].color.r > 0.0f);
    pool.update(0.6f);
    CHECK(pool.size() == 0); // out

    // Full: a new light replaces the one closest to going out.
    pool.add({0, 0, 0}, {1, 1, 1}, 5.0f, 10.0f);
    pool.add({1, 0, 0}, {1, 1, 1}, 5.0f, 0.2f); // goes out first
    pool.add({2, 0, 0}, {1, 1, 1}, 5.0f, 10.0f);
    pool.add({3, 0, 0}, {1, 1, 1}, 5.0f, 10.0f);
    pool.add({9, 0, 0}, {1, 1, 1}, 5.0f, 10.0f);
    CHECK(pool.size() == 4);
    lights.clear();
    pool.collect(lights);
    bool hasShort = false, hasNew = false;
    for (const PointLight& l : lights) {
        hasShort |= l.position.x == 1.0f;
        hasNew |= l.position.x == 9.0f;
    }
    CHECK_FALSE(hasShort);
    CHECK(hasNew);

    // A burning (flickering) light stays lit through most of its life.
    LightPool fire(2);
    fire.add({0, 0, 0}, {10, 4, 1}, 8.0f, 6.0f, true);
    for (int i = 0; i < 240; ++i) {
        fire.update(1.0f / 60.0f);
        lights.clear();
        fire.collect(lights);
        REQUIRE(lights.size() == 1);
        CHECK(lights[0].color.r > 3.0f);
        CHECK(lights[0].color.r <= 10.0f);
    }
}

TEST_CASE("Decal pool: scorches fade at the end of their life and the oldest go first")
{
    DecalPool pool(3, 10.0f, 4.0f);
    pool.add({0, 0, 0}, 1.0f);
    std::vector<Decal> decals;
    pool.collect(decals);
    REQUIRE(decals.size() == 1);
    CHECK(decals[0].opacity == doctest::Approx(1.0f));
    pool.update(5.0f);
    decals.clear();
    pool.collect(decals);
    CHECK(decals[0].opacity == doctest::Approx(1.0f)); // not fading yet
    pool.update(3.0f);
    decals.clear();
    pool.collect(decals);
    CHECK(decals[0].opacity == doctest::Approx(0.5f)); // 2 s of its 4 s fade left
    pool.update(2.5f);
    CHECK(pool.size() == 0);

    for (int i = 0; i < 5; ++i)
        pool.add({static_cast<float>(i), 0, 0}, 1.0f);
    CHECK(pool.size() == 3);
    decals.clear();
    pool.collect(decals);
    CHECK(decals.front().center.x == 2.0f); // 0 and 1, the oldest, were replaced
    CHECK(decals.back().center.x == 4.0f);

    DecalPool none(0);
    none.add({0, 0, 0}, 1.0f);
    CHECK(none.size() == 0);
}

TEST_CASE("Choosing a frame's lights: the near and bright, within the cap")
{
    std::vector<PointLight> lights;
    lights.push_back({{0, 0, 5}, {10, 10, 10}, 6.0f});    // near and bright
    lights.push_back({{0, 0, 400}, {100, 100, 100}, 6.0f}); // out of range
    lights.push_back({{0, 0, 30}, {1, 1, 1}, 6.0f});      // far and dim
    lights.push_back({{0, 0, 10}, {0, 0, 0}, 6.0f});      // dark
    const std::vector<PointLight> two = selectLights(lights, {0, 0, 0}, 2);
    REQUIRE(two.size() == 2);
    CHECK(two[0].position.z == 5.0f);
    CHECK(two[1].position.z == 30.0f);
    CHECK(selectLights(lights, {0, 0, 0}, 1).size() == 1);
    CHECK(selectLights({}, {0, 0, 0}, 16).empty());
}

TEST_CASE("32 tanks firing: the pools stay capped and a frame's effects stay bounded")
{
    // What the client's events add (Game::consumeEvents): every tank fires a
    // few times a second, every shot hits, one in four explodes, and a tank
    // dies every couple of seconds and burns. A minute at 60 frames a second.
    LightPool lights(64);
    DecalPool decals(128);
    std::vector<PointLight> frameLights;
    std::vector<Decal> frameDecals;
    constexpr int kTanks = 32;
    constexpr int kFrames = 60 * 60;
    std::size_t maxLights = 0, maxDecals = 0, maxShaded = 0;
    const auto start = std::chrono::steady_clock::now();
    for (int frame = 0; frame < kFrames; ++frame) {
        for (int tank = 0; tank < kTanks; ++tank) {
            if ((frame + tank * 7) % 15 != 0) // four shots a second each
                continue;
            const float a = static_cast<float>(tank) / kTanks * 6.2831853f;
            const glm::vec3 muzzle(std::cos(a) * 60.0f, 2.0f, std::sin(a) * 60.0f);
            const glm::vec3 hit = muzzle * 0.3f;
            lights.add(muzzle, {15, 11, 7}, 7.0f, 0.09f);
            lights.add(hit, {10, 8, 5}, 4.0f, 0.18f);
            decals.add(hit, 0.8f);
            if (tank % 4 == 0) {
                lights.add(hit, {90, 50, 20}, 9.0f, 0.5f);
                decals.add(hit, 2.0f);
            }
        }
        if (frame % 120 == 0) {
            lights.add({0, 1, 0}, {120, 60, 24}, 14.0f, 0.6f);
            lights.add({0, 1.6f, 0}, {22, 9, 3}, 8.0f, 6.0f, true);
            decals.add({0, 0, 0}, 3.2f);
        }
        lights.update(1.0f / 60.0f);
        decals.update(1.0f / 60.0f);
        frameLights.clear();
        lights.collect(frameLights);
        frameDecals.clear();
        decals.collect(frameDecals);
        const std::vector<PointLight> shaded = selectLights(frameLights, {0, 30, -80}, kMaxFrameLights);
        maxLights = std::max(maxLights, lights.size());
        maxDecals = std::max(maxDecals, frameDecals.size());
        maxShaded = std::max(maxShaded, shaded.size());
    }
    const double perFrameMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / kFrames;
    MESSAGE("effects CPU per frame: " << perFrameMs << " ms; lights " << maxLights << ", decals " << maxDecals
                                      << ", shaded " << maxShaded);
    CHECK(maxLights <= lights.capacity());
    // Everyone firing in the same frame: full, and no more.
    for (int i = 0; i < 4 * kTanks; ++i)
        lights.add({static_cast<float>(i), 1, 0}, {15, 11, 7}, 7.0f, 0.09f);
    CHECK(lights.size() == lights.capacity());
    CHECK(maxDecals == decals.capacity());
    CHECK(maxDecals <= kMaxFrameDecals); // one instanced draw
    CHECK(maxShaded == kMaxFrameLights);
    CHECK(perFrameMs < 1.0); // a small part of a 16 ms frame, even in Debug
}
