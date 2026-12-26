// Frame effects (Phase 11 milestone 4): the presets' switches, the capped
// light and decal pools, choosing the lights a frame shades, and a busy
// battle's load on them.
//
// The GPU side (the passes' cost on a real card) can't be measured without a
// window; this checks what bounds it: however much is fired, the shader gets
// at most MAX_FRAME_LIGHTS lights and one instanced draw of at most
// MAX_FRAME_DECALS decals, and the CPU work per frame stays small.

#include "render/Effects.h"

#include <doctest/doctest.h>

#include <glm/geometric.hpp>

#include <chrono>
#include <cmath>
#include <vector>

using namespace tg::render;

TEST_CASE("Effect presets and switches")
{
    const EffectSettings low = EffectsFor(Quality::LOW), medium = EffectsFor(Quality::MEDIUM),
                         high = EffectsFor(Quality::HIGH);
    CHECK((low.fxaa && low.decals && !low.bloom && !low.ssao && !low.lights));
    CHECK((medium.fxaa && medium.decals && medium.bloom && medium.lights && !medium.ssao));
    CHECK(high == EffectSettings{true, true, true, true, true});

    EffectSettings e = low;
    for (const std::string_view name : EFFECT_NAMES)
    {
        bool* flag = EffectSwitch(e, name);
        REQUIRE(flag != nullptr);
        *flag = true;
    }
    CHECK(e == high); // every name reaches its own switch
    CHECK(EffectSwitch(e, "motion_blur") == nullptr);
}

TEST_CASE("Light pool: lights fade, go out and stay capped")
{
    LightPool pool(4);
    pool.Add({0, 1, 0}, {10, 5, 2}, 6.0f, 1.0f);
    std::vector<PointLight> lights;
    pool.Collect(lights);
    REQUIRE(lights.size() == 1);
    CHECK(lights[0].color.r == doctest::Approx(10.0f)); // full at the start
    pool.Update(0.5f);
    lights.clear();
    pool.Collect(lights);
    REQUIRE(lights.size() == 1);
    CHECK(lights[0].color.r < 10.0f); // dimming
    CHECK(lights[0].color.r > 0.0f);
    pool.Update(0.6f);
    CHECK(pool.Size() == 0); // out

    // Full: a new light replaces the one closest to going out.
    pool.Add({0, 0, 0}, {1, 1, 1}, 5.0f, 10.0f);
    pool.Add({1, 0, 0}, {1, 1, 1}, 5.0f, 0.2f); // goes out first
    pool.Add({2, 0, 0}, {1, 1, 1}, 5.0f, 10.0f);
    pool.Add({3, 0, 0}, {1, 1, 1}, 5.0f, 10.0f);
    pool.Add({9, 0, 0}, {1, 1, 1}, 5.0f, 10.0f);
    CHECK(pool.Size() == 4);
    lights.clear();
    pool.Collect(lights);
    bool hasShort = false, hasNew = false;
    for (const PointLight& l : lights)
    {
        hasShort |= l.position.x == 1.0f;
        hasNew |= l.position.x == 9.0f;
    }
    CHECK_FALSE(hasShort);
    CHECK(hasNew);

    // A burning (flickering) light stays lit through most of its life.
    LightPool fire(2);
    fire.Add({0, 0, 0}, {10, 4, 1}, 8.0f, 6.0f, true);
    for (int i = 0; i < 240; ++i)
    {
        fire.Update(1.0f / 60.0f);
        lights.clear();
        fire.Collect(lights);
        REQUIRE(lights.size() == 1);
        CHECK(lights[0].color.r > 3.0f);
        CHECK(lights[0].color.r <= 10.0f);
    }
}

TEST_CASE("Decal pool: scorches fade at the end of their life and the oldest go first")
{
    DecalPool pool(3, 10.0f, 4.0f);
    pool.Add({0, 0, 0}, 1.0f);
    std::vector<Decal> decals;
    pool.Collect(decals);
    REQUIRE(decals.size() == 1);
    CHECK(decals[0].opacity == doctest::Approx(1.0f));
    pool.Update(5.0f);
    decals.clear();
    pool.Collect(decals);
    CHECK(decals[0].opacity == doctest::Approx(1.0f)); // not fading yet
    pool.Update(3.0f);
    decals.clear();
    pool.Collect(decals);
    CHECK(decals[0].opacity == doctest::Approx(0.5f)); // 2 s of its 4 s fade left
    pool.Update(2.5f);
    CHECK(pool.Size() == 0);

    for (int i = 0; i < 5; ++i)
    {
        pool.Add({static_cast<float>(i), 0, 0}, 1.0f);
    }
    CHECK(pool.Size() == 3);
    decals.clear();
    pool.Collect(decals);
    CHECK(decals.front().center.x == 2.0f); // 0 and 1, the oldest, were replaced
    CHECK(decals.back().center.x == 4.0f);

    DecalPool none(0);
    none.Add({0, 0, 0}, 1.0f);
    CHECK(none.Size() == 0);
}

TEST_CASE("Choosing a frame's lights: the near and bright, within the cap")
{
    std::vector<PointLight> lights;
    lights.push_back({{0, 0, 5}, {10, 10, 10}, 6.0f});      // near and bright
    lights.push_back({{0, 0, 400}, {100, 100, 100}, 6.0f}); // out of range
    lights.push_back({{0, 0, 30}, {1, 1, 1}, 6.0f});        // far and dim
    lights.push_back({{0, 0, 10}, {0, 0, 0}, 6.0f});        // dark
    const std::vector<PointLight> two = SelectLights(lights, {0, 0, 0}, 2);
    REQUIRE(two.size() == 2);
    CHECK(two[0].position.z == 5.0f);
    CHECK(two[1].position.z == 30.0f);
    CHECK(SelectLights(lights, {0, 0, 0}, 1).size() == 1);
    CHECK(SelectLights({}, {0, 0, 0}, 16).empty());
}

TEST_CASE("32 tanks firing: the pools stay capped and a frame's effects stay bounded")
{
    // What the client's events add (Game::ConsumeEvents): every tank fires a
    // few times a second, every shot hits, one in four explodes, and a tank
    // dies every couple of seconds and burns. A minute at 60 frames a second.
    LightPool lights(64);
    DecalPool decals(128);
    std::vector<PointLight> frameLights;
    std::vector<Decal> frameDecals;
    constexpr int TANKS = 32;
    constexpr int FRAMES = 60 * 60;
    std::size_t maxLights = 0, maxDecals = 0, maxShaded = 0;
    const auto start = std::chrono::steady_clock::now();
    for (int frame = 0; frame < FRAMES; ++frame)
    {
        for (int tank = 0; tank < TANKS; ++tank)
        {
            if ((frame + tank * 7) % 15 != 0) // four shots a second each
            {
                continue;
            }
            const float a = static_cast<float>(tank) / TANKS * 6.2831853f;
            const glm::vec3 muzzle(std::cos(a) * 60.0f, 2.0f, std::sin(a) * 60.0f);
            const glm::vec3 hit = muzzle * 0.3f;
            lights.Add(muzzle, {15, 11, 7}, 7.0f, 0.09f);
            lights.Add(hit, {10, 8, 5}, 4.0f, 0.18f);
            decals.Add(hit, 0.8f);
            if (tank % 4 == 0)
            {
                lights.Add(hit, {90, 50, 20}, 9.0f, 0.5f);
                decals.Add(hit, 2.0f);
            }
        }
        if (frame % 120 == 0)
        {
            lights.Add({0, 1, 0}, {120, 60, 24}, 14.0f, 0.6f);
            lights.Add({0, 1.6f, 0}, {22, 9, 3}, 8.0f, 6.0f, true);
            decals.Add({0, 0, 0}, 3.2f);
        }
        lights.Update(1.0f / 60.0f);
        decals.Update(1.0f / 60.0f);
        frameLights.clear();
        lights.Collect(frameLights);
        frameDecals.clear();
        decals.Collect(frameDecals);
        const std::vector<PointLight> shaded = SelectLights(frameLights, {0, 30, -80}, MAX_FRAME_LIGHTS);
        maxLights = std::max(maxLights, lights.Size());
        maxDecals = std::max(maxDecals, frameDecals.size());
        maxShaded = std::max(maxShaded, shaded.size());
    }
    const double perFrameMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / FRAMES;
    MESSAGE("effects CPU per frame: " << perFrameMs << " ms; lights " << maxLights << ", decals " << maxDecals
                                      << ", shaded " << maxShaded);
    CHECK(maxLights <= lights.Capacity());
    // Everyone firing in the same frame: full, and no more.
    for (int i = 0; i < 4 * TANKS; ++i)
    {
        lights.Add({static_cast<float>(i), 1, 0}, {15, 11, 7}, 7.0f, 0.09f);
    }
    CHECK(lights.Size() == lights.Capacity());
    CHECK(maxDecals == decals.Capacity());
    CHECK(maxDecals <= MAX_FRAME_DECALS); // one instanced draw
    CHECK(maxShaded == MAX_FRAME_LIGHTS);
    CHECK(perFrameMs < 1.0); // a small part of a 16 ms frame, even in Debug
}
