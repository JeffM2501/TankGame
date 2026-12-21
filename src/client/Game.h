#pragma once

// A game session in the client: either offline (a local World) or online
// (a ClientSession predicting against an authoritative server). Both produce a
// ClientView that is drawn the same way.

#include "core/FixedTimestep.h"
#include "game/ClientSession.h"
#include "net/Transport.h"
#include "render/Model.h"
#include "render/Renderer.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/World.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

union SDL_Event;
struct SDL_Window;

namespace tg::client {

struct GameOptions {
    std::string chassis = "medium";
    std::string weapon = "blaster";
    std::string map = "proving_ground"; // offline only; online the server picks
    bool autopilot = false;             // drives and fires on its own (smoke tests, demos)

    std::string connectHost; // empty = offline
    std::uint16_t port = 0;
    std::string playerName = "player";
    net::LinkSimulation link;
};

class Game {
public:
    Game();
    ~Game();

    bool init(SDL_Window* window, const GameOptions& options, std::string* error);
    void handleEvent(const SDL_Event& event);
    // Advances by real elapsed seconds and renders. Returns false on a fatal error.
    bool frame(double elapsedSeconds);
    [[nodiscard]] bool wantsQuit() const { return m_quit; }
    [[nodiscard]] const char* backendName() const { return m_renderer.backendName(); }
    // Short status for the window title (network stats when online).
    [[nodiscard]] std::string statusText() const;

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

    bool connect(std::string* error);
    bool loadMap(const std::string& name, std::optional<sim::Map>& map, std::filesystem::path* path,
                 std::string* error);
    [[nodiscard]] const sim::World& world() const;
    [[nodiscard]] std::uint32_t localTankId() const;

    sim::TankInput sampleInput();
    void setMouseCaptured(bool captured);
    void consumeEvents(const std::vector<sim::SimEvent>& events);
    bool stepOnline(double elapsedSeconds);
    void stepOffline(double elapsedSeconds);
    game::ClientView offlineView(float alpha) const;
    void draw(const game::ClientView& view);
    void drawHud(const glm::mat4& viewProj, const sim::Tank& player, glm::vec3 aimPoint);

    SDL_Window* m_window = nullptr;
    GameOptions m_options;
    std::filesystem::path m_dataDir;
    render::Renderer m_renderer;
    render::MeshId m_cube = render::kInvalidMesh;
    render::MeshId m_ground = render::kInvalidMesh;
    std::map<std::string, TankVisual> m_tankVisuals; // by chassis id

    sim::Defs m_defs;
    FixedTimestep m_clock{60.0};

    // Offline.
    std::unique_ptr<sim::World> m_world;
    std::uint32_t m_offlineTankId = 0;
    std::vector<sim::Tank> m_prevTanks;
    std::vector<sim::Projectile> m_prevProjectiles;

    // Online.
    std::unique_ptr<net::EnetClientTransport> m_transport;
    std::unique_ptr<game::ClientSession> m_session;
    std::vector<net::TransportEvent> m_netEvents;

    glm::mat4 m_lastViewProj{1.0f};
    glm::vec3 m_lastCameraPos{0.0f};
    float m_aimYaw = 0.0f;
    float m_aimPitch = 0.0f;
    bool m_aimInitialized = false;
    bool m_mouseCaptured = false;
    bool m_quit = false;
    float m_hitMarker = 0.0f;
    std::vector<float> m_targetFlash; // per target, seconds remaining
    std::vector<Effect> m_effects;
};

} // namespace tg::client
