#pragma once

// Explosions, as particles: a white-hot flash, a billowing fireball of puffs
// that cool from yellow to deep red, smoke that rises and spreads, sparks that
// arc out under gravity, tumbling debris that bounces off the world, and a
// shockwave ring along the ground. A destroyed tank adds cook-off bursts and a
// wreck that smokes for a while. Purely cosmetic: the client spawns them from
// sim events and nothing reads them back.
//
// Fire, flash and sparks are drawn unlit with HDR colours, so bloom makes them
// glow; smoke and debris are lit, so the sun shapes them.

#include "render/Renderer.h"

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <cstdint>
#include <functional>
#include <random>
#include <vector>

namespace tg::render
{

// Unit-diameter low-poly ball with flat faces (an icosahedron, split
// `subdivisions` times): the puffs' chunky look.
MeshData MakePuff(int subdivisions = 1);

// How a nozzle's flame looks: Turbo Boost burns blue-white like an
// afterburner; Jump Jets roar yellow-orange.
enum class Thrust : std::uint8_t
{
    TURBO,
    JETS
};

// Bursts of light for things that aren't explosions (Explosions::EmitBurst).
enum class Burst : std::uint8_t
{
    PICKUP, // collecting armor or ammo: a ring along the ground, motes rising round the tank
    HEAL,   // being repaired: motes drifting up off the tank
    DRONE,  // a drone unfolding: a flash, a small ring, sparkles
    FLAG,   // a flag captured, dropped or returned: a tall column of light and a wide ring
    MUZZLE, // a shot leaving the barrel: a quick flash
};

class Explosions
{
public:
    // How far a ray goes before it hits the world (maxDistance if nothing):
    // debris bounces off what it finds.
    using Raycast = std::function<float(const glm::vec3& origin, const glm::vec3& dir, float maxDistance)>;

    struct Meshes
    {
        MeshId puff = INVALID_MESH;               // MakePuff()
        MeshId cube = INVALID_MESH;               // MakeCube()
        MeshId cylinder = INVALID_MESH;           // MakeCylinder(): shell casings (a cube if missing)
        MaterialId shinyMetal = DEFAULT_MATERIAL; // polished metal, white: casings' brass
    };

    static constexpr std::size_t MAX_PARTICLES = 3000;

    explicit Explosions(std::uint32_t seed = 0x5eed);

    // A splash weapon's blast; `radius` is its damage radius. `onGround` adds
    // a shockwave ring along the ground and kicked-up dirt.
    void Blast(const glm::vec3& position, float radius, bool onGround);
    // A tank blowing up: a big blast, cook-off bursts, debris (some in its
    // `paint` colour) and a wreck that smokes for `smokeSeconds`.
    void TankDestroyed(const glm::vec3& position, const glm::vec3& paint, float smokeSeconds = 6.0f);
    // A practice target breaking: a blast and pieces of it.
    void TargetDestroyed(const glm::vec3& position, const glm::vec3& color);
    // A shot hitting without splash: a puff and a few sparks of its colour.
    void Impact(const glm::vec3& position, const glm::vec3& color);
    // A burst of light in `color` (display colour; made to glow here).
    void EmitBurst(const glm::vec3& position, const glm::vec3& color, Burst style);
    // One nozzle firing for `dt` seconds: flame licks streaming out along
    // `dir` and wisps of smoke. `ground` is how far along `dir` the flame
    // meets the world (infinity if it doesn't): close, it kicks up dust there.
    // `scale` sizes it with the part.
    void EmitThrust(const glm::vec3& position, const glm::vec3& dir, Thrust style, float dt, float ground,
                    float scale = 1.0f);
    // A spent shell casing flicked out of a gun's breech at `port`: thrown
    // along `eject` (roughly sideways and up), carried along by `inherit` (the
    // tank's velocity), tumbling, bouncing off the world and lying there a
    // moment. `size` is its length: a big one is thrown slower, tumbles
    // lazier and lies longer. `metal` makes its body shiny (its brass head
    // always is). A wisp of smoke follows it out.
    // A rocket's exhaust trail for the stretch its nozzle moved this frame,
    // `from` to `to`: flame licks of `color` (display colour) at the newest
    // end, and smoke puffs every little way that hang in the air, spread and
    // fade. Spaced by distance, so a fast rocket leaves no gaps.
    void Trail(const glm::vec3& from, const glm::vec3& to, const glm::vec3& color, float scale = 1.0f);
    void Casing(const glm::vec3& port, const glm::vec3& eject, const glm::vec3& inherit = glm::vec3(0.0f),
                float size = 0.22f, const glm::vec3& color = {0.95f, 0.68f, 0.26f}, bool metal = true);

    void Update(float dt, const Raycast& raycast);
    // A nozzle's steady flame, drawn this frame: a glowing cone with a hotter
    // core, flickering with `time`. Pair it with EmitThrust() for what streams off.
    static void DrawFlame(Renderer& renderer, const Meshes& meshes, const glm::vec3& position, const glm::vec3& dir,
                          Thrust style, float time, float scale = 1.0f);
    // Queues every live particle (the renderer sorts the see-through ones).
    void Draw(Renderer& renderer, const Meshes& meshes) const;
    void Clear();

    [[nodiscard]] std::size_t ParticleCount() const
    {
        return m_particles.size();
    }
    [[nodiscard]] std::size_t EmitterCount() const
    {
        return m_emitters.size();
    }
    // Where every piece of debris is (tests: it lands rather than falling through).
    [[nodiscard]] std::vector<glm::vec3> DebrisPositions() const;
    // Where every shell casing is.
    [[nodiscard]] std::vector<glm::vec3> CasingPositions() const;

private:
    enum class Kind : std::uint8_t
    {
        FLASH,
        FIRE,
        SMOKE,
        SPARK,
        DEBRIS,
        RING,
        FLAME,
        CASING
    };
    struct Particle
    {
        Kind kind = Kind::FIRE;
        glm::vec3 position{0.0f};
        glm::vec3 velocity{0.0f};
        glm::vec3 spinAxis{0.0f, 1.0f, 0.0f};
        glm::vec4 color{1.0f};
        glm::vec3 endColor{0.0f}; // flames: what they cool to; casings: their brass head
        float startSize = 1.0f;
        float endSize = 1.0f;
        float age = 0.0f; // below 0: not started yet (cook-offs)
        float life = 1.0f;
        float gravity = 0.0f; // m/s^2 down
        float drag = 0.0f;    // fraction of velocity lost per second
        float spin = 0.0f;    // radians per second
        float angle = 0.0f;
        bool resting = false; // debris that has stopped
        bool metal = false;   // casings: a shiny body
    };
    // A wreck's smoke: puffs at `rate` per second until it runs out.
    struct Emitter
    {
        glm::vec3 position{0.0f};
        float timeLeft = 0.0f;
        float duration = 1.0f;
        float rate = 6.0f;
        float carry = 0.0f;
    };

    float Random(float lo, float hi);
    glm::vec3 RandomDirection();
    void Add(const Particle& p);
    void Fireball(const glm::vec3& position, float radius, float delay, int puffs);
    void Smoke(const glm::vec3& position, float radius, float delay, int puffs, float life);
    void Sparks(const glm::vec3& position, float speed, int count, const glm::vec3& hot, float delay);
    void Debris(const glm::vec3& position, float speed, int count, const glm::vec3& color, float size);
    void Ring(const glm::vec3& position, float radius, const glm::vec4& color = {2.2f, 1.2f, 0.45f, 0.4f},
              float life = 0.4f);
    void Motes(const glm::vec3& center, float radius, int count, const glm::vec3& glow, float rise, float life,
               float size);

    std::vector<Particle> m_particles;
    std::vector<Emitter> m_emitters;
    std::mt19937 m_rng;
};

} // namespace tg::render
