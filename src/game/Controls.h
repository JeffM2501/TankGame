#pragma once

// The keys and mouse buttons a player can change: what each does, what it is
// called in the settings and settings.json, and its usual keys. An input is a
// number (an SDL scancode, so keys keep their place on every keyboard layout,
// or a mouse button), so this needs no window library.

#include <array>
#include <cstddef>
#include <optional>
#include <string_view>

namespace tg::game
{

enum class ControlAction
{
    FORWARD,
    REVERSE,
    TURN_LEFT,
    TURN_RIGHT,
    FIRE,
    FIRE_ALT,
    ACTIVE,
    LOADOUT,
    SCOREBOARD,
    SCORE_LIST,
    RETICLE,
    CHAT,
    ROOMS,
    LOBBY,
    FRIENDS,
    PRESET_SCOUT,
    PRESET_SUPPORT,
    PRESET_SNIPER,
    PRESET_TANK,
    STARTER_LIGHT,
    STARTER_MEDIUM,
    STARTER_HEAVY,
    FULLSCREEN,
    PERFORMANCE,
    HELP,
    COUNT
};
inline constexpr std::size_t CONTROL_ACTIONS = static_cast<std::size_t>(ControlAction::COUNT);
inline constexpr std::size_t KEYS_PER_ACTION = 2;

// An input: 0 none, 1-511 an SDL scancode, MOUSE_INPUT + 1.. a mouse button
// (1 left, 2 middle, 3 right, then the side buttons).
inline constexpr int NO_INPUT = 0;
inline constexpr int SCANCODE_INPUTS = 512;
inline constexpr int MOUSE_INPUT = 1000;
inline constexpr int MAX_MOUSE_BUTTON = 8;
inline constexpr int ESCAPE_INPUT = 41; // always the menu

[[nodiscard]] constexpr bool IsMouseInput(int input)
{
    return input > MOUSE_INPUT && input <= MOUSE_INPUT + MAX_MOUSE_BUTTON;
}
// Whether an action can be put on it (Esc can't).
[[nodiscard]] constexpr bool IsBindable(int input)
{
    return IsMouseInput(input) || (input > NO_INPUT && input < SCANCODE_INPUTS && input != ESCAPE_INPUT);
}

struct ControlInfo
{
    ControlAction action;
    std::string_view id;   // in settings.json
    std::string_view name; // in the settings screen
    std::array<int, KEYS_PER_ACTION> defaults;
};
[[nodiscard]] const std::array<ControlInfo, CONTROL_ACTIONS>& ControlList();

// Which inputs do what. One input does at most one thing.
class Controls
{
public:
    Controls(); // the usual keys

    [[nodiscard]] const std::array<int, KEYS_PER_ACTION>& Keys(ControlAction action) const
    {
        return m_keys[static_cast<std::size_t>(action)];
    }
    [[nodiscard]] std::optional<ControlAction> ActionFor(int input) const;

    // Puts an input on an action's slot (NO_INPUT empties it), taking it from
    // whatever had it, which is returned. An input that can't be used changes nothing.
    std::optional<ControlAction> Bind(ControlAction action, std::size_t slot, int input);

    // Empty of every key: to fill from a file with Bind().
    [[nodiscard]] static Controls None();

    bool operator==(const Controls&) const = default;

private:
    std::array<std::array<int, KEYS_PER_ACTION>, CONTROL_ACTIONS> m_keys{};
};

} // namespace tg::game
