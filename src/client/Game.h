#pragma once

// Offline game session: runs the simulation locally at a fixed rate and draws
// it with interpolation. Phase 2 replaces the local World with prediction
// against an authoritative server.

#include "core/FixedTimestep.h"
#include "render/Model.h"
#include "render/Renderer.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/World.h"

#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

union SDL_Event;
struct SDL_Window;

namespace tg::client {

struct GameOptions {
    std::string chassis = "medium";
    std::string weapon = "blaster";
    std::string map = "proving_ground";
    bool autopilot = false; // drives and fires on its own (smoke tests, demos)
};

class Game {
public:
    bool init(SDL_Window* window, const GameOptions& options, std::string* error);
    void handleEvent(const SDL_Event& event);
    // Advances by real elapsed seconds and renders. Returns false on a fatal error.
    bool frame(double elapsedSeconds);
    [[nodiscard]] bool wantsQuit() const { return m_quit; }
    [[nodiscard]] const char* backendName() const { return m_renderer.backendName(); }

private:
    struct TankVisual {
        render::Model model;
        int turretNode = -1;
        int barrelNode = -1;
    };
    struct Effect {
        glm::vec3 position;
        glm::vec4 color;
        float size;
        float age = 0.0f;
        float duration;
    };

    sim::TankInput sampleInput();
    void setMouseCaptured(bool captured);
    void consumeEvents();
    void draw(float alpha);
    void drawHud(const glm::mat4& viewProj, const sim::Tank& player, glm::vec3 aimPoint);

    SDL_Window* m_window = nullptr;
    GameOptions m_options;
    render::Renderer m_renderer;
    render::MeshId m_cube = render::kInvalidMesh;
    render::MeshId m_ground = render::kInvalidMesh;
    std::map<std::string, TankVisual> m_tankVisuals; // by chassis id

    sim::Defs m_defs;
    std::unique_ptr<sim::World> m_world;
    std::uint32_t m_playerId = 0;
    FixedTimestep m_clock{60.0};
    std::vector<sim::Tank> m_prevTanks;
    std::vector<sim::Projectile> m_prevProjectiles;

    glm::mat4 m_lastViewProj{1.0f};
    glm::vec3 m_lastCameraPos{0.0f};
    float m_aimYaw = 0.0f;
    float m_aimPitch = 0.0f;
    bool m_mouseCaptured = false;
    bool m_quit = false;
    float m_time = 0.0f;
    float m_hitMarker = 0.0f;
    std::vector<float> m_targetFlash; // per target, seconds remaining
    std::vector<Effect> m_effects;
};

} // namespace tg::client
