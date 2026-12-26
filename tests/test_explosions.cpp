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

namespace
{

// A flat floor at y = 0: how far a ray goes before it reaches it.
float FloorRaycast(const glm::vec3& origin, const glm::vec3& dir, float maxDistance)
{
    if (dir.y >= -1e-6f || origin.y < 0.0f)
    {
        return maxDistance;
    }
    return std::min(origin.y / -dir.y, maxDistance);
}

void Run(Explosions& e, float seconds)
{
    for (float t = 0.0f; t < seconds; t += 1.0f / 60.0f)
    {
        e.Update(1.0f / 60.0f, FloorRaycast);
    }
}

} // namespace

TEST_CASE("A destroyed tank blows up, its debris lands, its wreck smokes, and it all dies away")
{
    Explosions e;
    e.TankDestroyed({0.0f, 0.0f, 0.0f}, {0.8f, 0.2f, 0.2f}, 6.0f);
    CHECK(e.ParticleCount() > 60);
    CHECK(e.EmitterCount() == 1);

    // Debris flies up, then comes down onto the floor and stays above it.
    Run(e, 0.3f);
    const auto flying = e.DebrisPositions();
    REQUIRE_FALSE(flying.empty());
    CHECK(std::any_of(flying.begin(), flying.end(),
                      [](const glm::vec3& p)
                      {
                          return p.y > 1.5f;
                      }));
    Run(e, 2.0f);
    const auto landed = e.DebrisPositions();
    REQUIRE_FALSE(landed.empty());
    for (const glm::vec3& p : landed)
    {
        CHECK(p.y >= -0.05f);
    }
    CHECK(std::count_if(landed.begin(), landed.end(),
                        [](const glm::vec3& p)
                        {
                            return p.y < 0.6f;
                        }) > static_cast<long>(landed.size() / 2));

    // The wreck still smokes after the blast has gone...
    Run(e, 2.5f);
    CHECK(e.EmitterCount() == 1);
    CHECK(e.ParticleCount() > 0);
    // ...and then stops, and the last of the smoke clears.
    Run(e, 6.0f);
    CHECK(e.EmitterCount() == 0);
    CHECK(e.ParticleCount() == 0);
}

TEST_CASE("Jets stream flame, die where it meets the ground, and kick up dust there")
{
    const glm::vec3 nozzle{0.0f, 3.0f, 0.0f};
    const glm::vec3 down{0.0f, -1.0f, 0.0f};
    // High up: flame and a little smoke, no dust.
    Explosions high;
    for (int i = 0; i < 30; ++i)
    {
        high.EmitThrust(nozzle, down, Thrust::JETS, 1.0f / 60.0f, std::numeric_limits<float>::infinity());
    }
    CHECK(high.ParticleCount() > 20);
    // Close to the ground: the same flame, plus dust blown along it.
    Explosions low;
    for (int i = 0; i < 30; ++i)
    {
        low.EmitThrust(nozzle, down, Thrust::JETS, 1.0f / 60.0f, 1.0f);
    }
    CHECK(low.ParticleCount() > high.ParticleCount());
    // The flame near the ground goes out sooner: after a short while only dust and smoke are left.
    Run(high, 0.15f);
    Run(low, 0.15f);
    // Turbo is a thinner stream than jets.
    Explosions turbo, jets;
    for (int i = 0; i < 60; ++i)
    {
        turbo.EmitThrust(nozzle, {0, 0, 1}, Thrust::TURBO, 1.0f / 60.0f, std::numeric_limits<float>::infinity());
        jets.EmitThrust(nozzle, {0, 0, 1}, Thrust::JETS, 1.0f / 60.0f, std::numeric_limits<float>::infinity());
    }
    CHECK(turbo.ParticleCount() < jets.ParticleCount());
    // It all dies away once the jets stop.
    Run(turbo, 2.0f);
    Run(jets, 2.0f);
    Run(low, 2.0f);
    CHECK(turbo.ParticleCount() == 0);
    CHECK(jets.ParticleCount() == 0);
    CHECK(low.ParticleCount() == 0);
}

TEST_CASE("Bursts of light spawn their motes and die away")
{
    for (Burst style : {Burst::PICKUP, Burst::HEAL, Burst::DRONE, Burst::FLAG, Burst::MUZZLE})
    {
        CAPTURE(static_cast<int>(style));
        Explosions fx;
        fx.EmitBurst({0, 1, 0}, {1.0f, 0.85f, 0.2f}, style);
        CHECK(fx.ParticleCount() > 0);
        CHECK(fx.EmitterCount() == 0); // nothing lingers
        Run(fx, 3.0f);
        CHECK(fx.ParticleCount() == 0);
    }
    // A capture is a bigger show than picking up ammo.
    Explosions pickup, flag;
    pickup.EmitBurst({0, 0, 0}, {1, 1, 1}, Burst::PICKUP);
    flag.EmitBurst({0, 0, 0}, {1, 1, 1}, Burst::FLAG);
    CHECK(flag.ParticleCount() > pickup.ParticleCount());
}

TEST_CASE("A rocket's trail leaves smoke all along its path, and it clears")
{
    // A fast stretch (a rocket moving 10 m in a frame) is covered end to end.
    Explosions fx;
    fx.Trail({0.0f, 2.0f, 0.0f}, {0.0f, 2.0f, 10.0f}, {1.0f, 0.5f, 0.15f});
    CHECK(fx.ParticleCount() > 30);
    Run(fx, 0.25f); // the fire is gone; the smoke hangs
    const std::size_t smoke = fx.ParticleCount();
    CHECK(smoke > 25);
    Run(fx, 0.5f);
    CHECK(fx.ParticleCount() == smoke);
    Run(fx, 2.0f);
    CHECK(fx.ParticleCount() == 0);
    // Standing still lays nothing.
    Explosions still;
    still.Trail({1, 1, 1}, {1, 1, 1}, {1, 1, 1});
    CHECK(still.ParticleCount() == 0);
}

TEST_CASE("Shell casings fly out sideways, land on the floor, and are gone soon after")
{
    Explosions fx;
    const glm::vec3 port{0.0f, 2.0f, 0.0f};
    fx.Casing(port, {1.0f, 0.6f, 0.0f});
    REQUIRE(fx.CasingPositions().size() == 1);
    CHECK(fx.ParticleCount() == 2); // the casing and a wisp of smoke

    Run(fx, 0.15f);
    const glm::vec3 flying = fx.CasingPositions().at(0);
    CHECK(flying.x > port.x + 0.3f); // thrown the way it was ejected
    CHECK(flying.y > port.y);        // and up, at first

    Run(fx, 1.2f);
    const auto landed = fx.CasingPositions();
    REQUIRE(landed.size() == 1);
    CHECK(landed[0].y >= -0.02f);
    CHECK(landed[0].y < 0.3f);

    Run(fx, 1.5f);
    CHECK(fx.ParticleCount() == 0);

    // A cannon's big shell is lobbed out slower, but lands and goes too.
    Explosions small, big;
    small.Casing(port, {1.0f, 0.6f, 0.0f});
    big.Casing(port, {1.0f, 0.6f, 0.0f}, glm::vec3(0.0f), 0.7f);
    Run(small, 0.15f);
    Run(big, 0.15f);
    CHECK(big.CasingPositions().at(0).x < small.CasingPositions().at(0).x);
    Run(big, 2.0f);
    REQUIRE(big.CasingPositions().size() == 1);
    CHECK(big.CasingPositions()[0].y >= -0.02f);
    Run(big, 3.0f);
    CHECK(big.ParticleCount() == 0);
}

TEST_CASE("Blasts scale with their radius, impacts are small, and the particle count is capped")
{
    Explosions small, big;
    small.Blast({0, 0, 0}, 2.0f, true);
    big.Blast({0, 0, 0}, 8.0f, true);
    CHECK(big.ParticleCount() > small.ParticleCount());

    Explosions air;
    air.Blast({0, 10, 0}, 3.0f, false); // no ring and no dirt in mid-air
    Explosions ground;
    ground.Blast({0, 0, 0}, 3.0f, true);
    CHECK(air.ParticleCount() < ground.ParticleCount());
    CHECK(air.DebrisPositions().empty());

    Explosions hit;
    hit.Impact({0, 1, 0}, {1.0f, 0.8f, 0.3f});
    CHECK(hit.ParticleCount() > 0);
    CHECK(hit.ParticleCount() < small.ParticleCount());
    Run(hit, 2.0f);
    CHECK(hit.ParticleCount() == 0);

    Explosions many;
    for (int i = 0; i < 200; ++i)
    {
        many.TankDestroyed({0, 0, 0}, {1, 1, 1});
    }
    CHECK(many.ParticleCount() == Explosions::MAX_PARTICLES);
    many.Clear();
    CHECK(many.ParticleCount() == 0);
    CHECK(many.EmitterCount() == 0);
}
