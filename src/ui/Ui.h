#pragma once

// RmlUi layer of the client: the combat HUD panel, a message feed and the
// loadout screen. Documents and styles live in data/ui/. Drawn on top of the
// scene through Renderer::setUiLayer.

#include "game/LoadoutEditor.h"
#include "sim/Defs.h"

#include <glm/vec3.hpp>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

union SDL_Event;

namespace tg::render {
class Renderer;
}

namespace tg::ui {

// What the HUD panel shows, filled in by the game each frame.
struct HudWeapon {
    std::string name;
    glm::vec3 color{1.0f};
    float ready = 1.0f;  // 0..1 cooldown progress
    bool usable = true;  // enough charge and ammo
    bool held = false;   // shield up
    int ammo = -1;       // -1 = unlimited
    int maxAmmo = 0;
};
struct HudState {
    bool visible = false;
    float hitPoints = 0.0f, maxHitPoints = 1.0f;
    float charge = 0.0f, capacitor = 1.0f;
    std::vector<HudWeapon> weapons;
    std::string activeName;  // empty = no active accessory
    std::string activeState; // "ready", "on", "12 s"...
    bool activeOn = false;
    std::string notice;      // centre of the screen (respawn countdown)
    std::string hint;        // bottom right
};

enum class MessageKind { Info, Good, Bad };

class Ui {
public:
    Ui();
    ~Ui();
    Ui(const Ui&) = delete;
    Ui& operator=(const Ui&) = delete;

    bool init(render::Renderer& renderer, const std::filesystem::path& dataDir, const sim::Defs& defs,
              std::string* error);
    void shutdown();

    // Passes an event to the UI. Returns true when the UI used it (the game
    // should then ignore it).
    bool handleEvent(SDL_Event& event);
    // Advances animations and the message feed; call once per frame.
    void update(float dt, const HudState& hud);

    void pushMessage(std::string text, MessageKind kind = MessageKind::Info);

    // Loadout screen.
    void openLoadout(const sim::Loadout& current, std::string applyNote);
    void closeLoadout();
    [[nodiscard]] bool loadoutOpen() const;
    // A build the player confirmed with "Deploy", once.
    std::optional<sim::Loadout> takeLoadoutChoice();

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

} // namespace tg::ui
