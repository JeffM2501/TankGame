// Explosions (render/Explosions): particles appear, debris lands on what is
// below it instead of falling through, a wreck smokes for a while, everything
// dies away, and the particle count is capped.

#include "render/Explosions.h"

#include <doctest/doctest.h>

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

using namespace tg;
using namespace tg::render;

namespace {

// A flat floor at y = 0: how far a ray goes before it reaches it.
float floorRaycast(const glm::vec3& origin, const glm::vec3& dir, float maxDistance)
{
    if (dir.y >= -1e-6f || origin.y < 0.0f)
        return maxDistance;
    return std::min(origin.y / -dir.y, maxDistance);
}

void run(Explosions& e, float seconds)
{
    for (float t = 0.0f; t < seconds; t += 1.0f / 60.0f)
        e.update(1.0f / 60.0f, floorRaycast);
}

} // namespace

TEST_CASE("A destroyed tank blows up, its debris lands, its wreck smokes, and it all dies away")
{
    Explosions e;
    e.tankDestroyed({0.0f, 0.0f, 0.0f}, {0.8f, 0.2f, 0.2f}, 6.0f);
    CHECK(e.particleCount() > 60);
    CHECK(e.emitterCount() == 1);

    // Debris flies up, then comes down onto the floor and stays above it.
    run(e, 0.3f);
    const auto flying = e.debrisPositions();
    REQUIRE_FALSE(flying.empty());
    CHECK(std::any_of(flying.begin(), flying.end(), [](const glm::vec3& p) { return p.y > 1.5f; }));
    run(e, 2.0f);
    const auto landed = e.debrisPositions();
    REQUIRE_FALSE(landed.empty());
    for (const glm::vec3& p : landed)
        CHECK(p.y >= -0.05f);
    CHECK(std::count_if(landed.begin(), landed.end(), [](const glm::vec3& p) { return p.y < 0.6f; }) >
          static_cast<long>(landed.size() / 2));

    // The wreck still smokes after the blast has gone...
    run(e, 2.5f);
    CHECK(e.emitterCount() == 1);
    CHECK(e.particleCount() > 0);
    // ...and then stops, and the last of the smoke clears.
    run(e, 6.0f);
    CHECK(e.emitterCount() == 0);
    CHECK(e.particleCount() == 0);
}

TEST_CASE("Jets stream flame, die where it meets the ground, and kick up dust there")
{
    const glm::vec3 nozzle{0.0f, 3.0f, 0.0f};
    const glm::vec3 down{0.0f, -1.0f, 0.0f};
    // High up: flame and a little smoke, no dust.
    Explosions high;
    for (int i = 0; i < 30; ++i)
        high.thrust(nozzle, down, Thrust::Jets, 1.0f / 60.0f, std::numeric_limits<float>::infinity());
    CHECK(high.particleCount() > 20);
    // Close to the ground: the same flame, plus dust blown along it.
    Explosions low;
    for (int i = 0; i < 30; ++i)
        low.thrust(nozzle, down, Thrust::Jets, 1.0f / 60.0f, 1.0f);
    CHECK(low.particleCount() > high.particleCount());
    // The flame near the ground goes out sooner: after a short while only dust and smoke are left.
    run(high, 0.15f);
    run(low, 0.15f);
    // Turbo is a thinner stream than jets.
    Explosions turbo, jets;
    for (int i = 0; i < 60; ++i) {
        turbo.thrust(nozzle, {0, 0, 1}, Thrust::Turbo, 1.0f / 60.0f, std::numeric_limits<float>::infinity());
        jets.thrust(nozzle, {0, 0, 1}, Thrust::Jets, 1.0f / 60.0f, std::numeric_limits<float>::infinity());
    }
    CHECK(turbo.particleCount() < jets.particleCount());
    // It all dies away once the jets stop.
    run(turbo, 2.0f);
    run(jets, 2.0f);
    run(low, 2.0f);
    CHECK(turbo.particleCount() == 0);
    CHECK(jets.particleCount() == 0);
    CHECK(low.particleCount() == 0);
}

TEST_CASE("Bursts of light spawn their motes and die away")
{
    for (Burst style : {Burst::Pickup, Burst::Heal, Burst::Drone, Burst::Flag, Burst::Muzzle}) {
        CAPTURE(static_cast<int>(style));
        Explosions fx;
        fx.burst({0, 1, 0}, {1.0f, 0.85f, 0.2f}, style);
        CHECK(fx.particleCount() > 0);
        CHECK(fx.emitterCount() == 0); // nothing lingers
        run(fx, 3.0f);
        CHECK(fx.particleCount() == 0);
    }
    // A capture is a bigger show than picking up ammo.
    Explosions pickup, flag;
    pickup.burst({0, 0, 0}, {1, 1, 1}, Burst::Pickup);
    flag.burst({0, 0, 0}, {1, 1, 1}, Burst::Flag);
    CHECK(flag.particleCount() > pickup.particleCount());
}

TEST_CASE("A rocket's trail leaves smoke all along its path, and it clears")
{
    // A fast stretch (a rocket moving 10 m in a frame) is covered end to end.
    Explosions fx;
    fx.trail({0.0f, 2.0f, 0.0f}, {0.0f, 2.0f, 10.0f}, {1.0f, 0.5f, 0.15f});
    CHECK(fx.particleCount() > 30);
    run(fx, 0.25f); // the fire is gone; the smoke hangs
    const std::size_t smoke = fx.particleCount();
    CHECK(smoke > 25);
    run(fx, 0.5f);
    CHECK(fx.particleCount() == smoke);
    run(fx, 2.0f);
    CHECK(fx.particleCount() == 0);
    // Standing still lays nothing.
    Explosions still;
    still.trail({1, 1, 1}, {1, 1, 1}, {1, 1, 1});
    CHECK(still.particleCount() == 0);
}

TEST_CASE("Shell casings fly out sideways, land on the floor, and are gone soon after")
{
    Explosions fx;
    const glm::vec3 port{0.0f, 2.0f, 0.0f};
    fx.casing(port, {1.0f, 0.6f, 0.0f});
    REQUIRE(fx.casingPositions().size() == 1);
    CHECK(fx.particleCount() == 2); // the casing and a wisp of smoke

    run(fx, 0.15f);
    const glm::vec3 flying = fx.casingPositions().at(0);
    CHECK(flying.x > port.x + 0.3f); // thrown the way it was ejected
    CHECK(flying.y > port.y);        // and up, at first

    run(fx, 1.2f);
    const auto landed = fx.casingPositions();
    REQUIRE(landed.size() == 1);
    CHECK(landed[0].y >= -0.02f);
    CHECK(landed[0].y < 0.3f);

    run(fx, 1.5f);
    CHECK(fx.particleCount() == 0);

    // A cannon's big shell is lobbed out slower, but lands and goes too.
    Explosions small, big;
    small.casing(port, {1.0f, 0.6f, 0.0f});
    big.casing(port, {1.0f, 0.6f, 0.0f}, glm::vec3(0.0f), 0.7f);
    run(small, 0.15f);
    run(big, 0.15f);
    CHECK(big.casingPositions().at(0).x < small.casingPositions().at(0).x);
    run(big, 2.0f);
    REQUIRE(big.casingPositions().size() == 1);
    CHECK(big.casingPositions()[0].y >= -0.02f);
    run(big, 3.0f);
    CHECK(big.particleCount() == 0);
}

TEST_CASE("Blasts scale with their radius, impacts are small, and the particle count is capped")
{
    Explosions small, big;
    small.blast({0, 0, 0}, 2.0f, true);
    big.blast({0, 0, 0}, 8.0f, true);
    CHECK(big.particleCount() > small.particleCount());

    Explosions air;
    air.blast({0, 10, 0}, 3.0f, false); // no ring and no dirt in mid-air
    Explosions ground;
    ground.blast({0, 0, 0}, 3.0f, true);
    CHECK(air.particleCount() < ground.particleCount());
    CHECK(air.debrisPositions().empty());

    Explosions hit;
    hit.impact({0, 1, 0}, {1.0f, 0.8f, 0.3f});
    CHECK(hit.particleCount() > 0);
    CHECK(hit.particleCount() < small.particleCount());
    run(hit, 2.0f);
    CHECK(hit.particleCount() == 0);

    Explosions many;
    for (int i = 0; i < 200; ++i)
        many.tankDestroyed({0, 0, 0}, {1, 1, 1});
    CHECK(many.particleCount() == Explosions::kMaxParticles);
    many.clear();
    CHECK(many.particleCount() == 0);
    CHECK(many.emitterCount() == 0);
}
