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
// Match bar along the top (mode, team scores, clock) and the scoreboard.
struct HudTeam {
    std::string name;
    glm::vec3 color{1.0f};
    int score = 0;
    bool mine = false;
    std::string flag; // capture the flag: "", "flag taken", "flag dropped"
};
struct HudScoreRow {
    std::string name;
    std::string team;   // empty in free-for-all
    glm::vec3 color{1.0f};
    int score = 0, kills = 0, deaths = 0, captures = 0;
    bool me = false;
    bool carrier = false; // carrying a flag
    bool alive = true;
};
struct HudMatch {
    std::string mode;     // "Capture the flag"; empty hides the bar
    std::string goal;     // "First to 3 captures"
    std::string clock;    // "8:41", or "" with no time limit
    std::string standing; // free-for-all: "2nd of 8 - 5 points"
    std::vector<HudTeam> teams;
    bool showCaptures = false;
    bool scoreboard = false; // held key or intermission
    std::vector<HudScoreRow> rows; // sorted
    bool sideList = false;           // compact always-on list, top right
    std::vector<HudScoreRow> side;   // its rows (the leaders, plus you)
    std::string banner;    // match result, during the intermission
    std::string bannerSub; // "Next match in 7 s"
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
    HudMatch match;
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
