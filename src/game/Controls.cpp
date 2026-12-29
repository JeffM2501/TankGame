#include "game/Controls.h"

namespace tg::game
{

const std::array<ControlInfo, CONTROL_ACTIONS>& ControlList()
{
    using enum ControlAction;
    // Scancodes are USB key numbers: A is 4, Enter 40, F1 58, Right arrow 79.
    static const std::array<ControlInfo, CONTROL_ACTIONS> LIST{{
        {FORWARD, "forward", "Drive forward", {26, 82}},                                   // W, Up
        {REVERSE, "reverse", "Reverse", {22, 81}},                                         // S, Down
        {TURN_LEFT, "turnLeft", "Turn left", {4, 80}},                                     // A, Left
        {TURN_RIGHT, "turnRight", "Turn right", {7, 79}},                                  // D, Right
        {FIRE, "fire", "Fire main weapon", {MOUSE_INPUT + 1, NO_INPUT}},                   // left button
        {FIRE_ALT, "fireAlternate", "Fire alternate weapon", {MOUSE_INPUT + 3, NO_INPUT}}, // right button
        {ACTIVE, "active", "Active accessory", {44, NO_INPUT}},                            // Space
        {LOADOUT, "loadout", "Loadout screen", {43, NO_INPUT}},                            // Tab
        {SCOREBOARD, "scoreboard", "Scoreboard (hold)", {20, NO_INPUT}},                   // Q
        {SCORE_LIST, "scoreList", "Show or hide the score list", {5, NO_INPUT}},           // B
        {RETICLE, "crosshair", "Crosshair mode", {21, NO_INPUT}},                          // R
        {CHAT, "chat", "Chat", {40, 88}},                                                  // Enter, keypad Enter
        {ROOMS, "rooms", "Room browser", {65, NO_INPUT}},                                  // F8
        {LOBBY, "lobby", "Back to the lobby", {67, NO_INPUT}},                             // F10
        {FRIENDS, "friends", "Friends", {66, NO_INPUT}},                                   // F9
        {PRESET_SCOUT, "presetScout", "Scout preset", {58, NO_INPUT}},                     // F1
        {PRESET_SUPPORT, "presetSupport", "Support preset", {59, NO_INPUT}},               // F2
        {PRESET_SNIPER, "presetSniper", "Sniper preset", {60, NO_INPUT}},                  // F3
        {PRESET_TANK, "presetTank", "Tank preset", {61, NO_INPUT}},                        // F4
        {STARTER_LIGHT, "starterLight", "Light starter build", {62, NO_INPUT}},            // F5
        {STARTER_MEDIUM, "starterMedium", "Medium starter build", {63, NO_INPUT}},         // F6
        {STARTER_HEAVY, "starterHeavy", "Heavy starter build", {64, NO_INPUT}},            // F7
        {FULLSCREEN, "fullscreen", "Full screen on or off", {68, NO_INPUT}},               // F11
        {PERFORMANCE, "performance", "Performance overlay", {19, NO_INPUT}},               // P
        {HELP, "help", "Show or hide the controls", {11, NO_INPUT}},                       // H
    }};
    return LIST;
}

Controls::Controls()
{
    for (const ControlInfo& c : ControlList())
    {
        m_keys[static_cast<std::size_t>(c.action)] = c.defaults;
    }
}

Controls Controls::None()
{
    Controls c;
    c.m_keys = {};
    return c;
}

std::optional<ControlAction> Controls::ActionFor(int input) const
{
    if (input == NO_INPUT)
    {
        return std::nullopt;
    }
    for (std::size_t a = 0; a < m_keys.size(); ++a)
    {
        for (const int key : m_keys[a])
        {
            if (key == input)
            {
                return static_cast<ControlAction>(a);
            }
        }
    }
    return std::nullopt;
}

std::optional<ControlAction> Controls::Bind(ControlAction action, std::size_t slot, int input)
{
    if (action >= ControlAction::COUNT || slot >= KEYS_PER_ACTION || (input != NO_INPUT && !IsBindable(input)))
    {
        return std::nullopt;
    }
    const auto had = ActionFor(input);
    if (had)
    {
        for (int& key : m_keys[static_cast<std::size_t>(*had)])
        {
            if (key == input)
            {
                key = NO_INPUT;
            }
        }
    }
    m_keys[static_cast<std::size_t>(action)][slot] = input;
    return had == action ? std::nullopt : had;
}

} // namespace tg::game
