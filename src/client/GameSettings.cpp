// The settings screen: the mouse, the keys and the display, applied as they
// are changed and kept in settings.json. (Graphics quality, effects and
// volumes, on the same screen, are in Game.cpp.)

#include "client/Game.h"

#include "client/Browser.h"
#include "core/Log.h"
#include "core/Paths.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>

namespace tg::client
{

namespace
{

// "W", "Left Ctrl", "Left mouse": keys as this keyboard's layout labels them.
std::string InputName(int input)
{
    if (game::IsMouseInput(input))
    {
        switch (const int button = input - game::MOUSE_INPUT)
        {
        case SDL_BUTTON_LEFT:
            return "Left mouse";
        case SDL_BUTTON_MIDDLE:
            return "Middle mouse";
        case SDL_BUTTON_RIGHT:
            return "Right mouse";
        default:
            return std::format("Mouse {}", button);
        }
    }
    if (input == game::NO_INPUT)
    {
        return {};
    }
    const auto scancode = static_cast<SDL_Scancode>(input);
    std::string name = SDL_GetKeyName(SDL_GetKeyFromScancode(scancode, SDL_KMOD_NONE, false));
    if (name.empty())
    {
        name = SDL_GetScancodeName(scancode);
    }
    return name.empty() ? std::format("Key {}", input) : name;
}

// Shows a folder in the system's file manager.
bool OpenFolder(const std::filesystem::path& folder)
{
    if (folder.empty())
    {
        return false;
    }
#ifdef _WIN32
    const std::string url = PathText(folder); // a plain path does, and a %-coded one might not
#else
    std::string url = "file://";
    for (const char c : PathText(folder))
    {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                           std::string_view("/-._~").find(c) != std::string_view::npos;
        url += plain ? std::string(1, c) : std::format("%{:02X}", static_cast<unsigned char>(c));
    }
#endif
    if (!SDL_OpenURL(url.c_str()))
    {
        TG_WARN("cannot open {}: {}", url, SDL_GetError());
        return false;
    }
    return true;
}

std::string ControlName(game::ControlAction action)
{
    return std::string(game::ControlList()[static_cast<std::size_t>(action)].name);
}

} // namespace

bool Game::Held(game::ControlAction action) const
{
    const bool* keys = SDL_GetKeyboardState(nullptr);
    const SDL_MouseButtonFlags buttons = SDL_GetMouseState(nullptr, nullptr);
    const auto& inputs = m_settings.controls.Keys(action);
    return std::any_of(inputs.begin(), inputs.end(),
                       [&](int input)
                       {
                           if (game::IsMouseInput(input))
                           {
                               return (buttons & SDL_BUTTON_MASK(input - game::MOUSE_INPUT)) != 0;
                           }
                           return input != game::NO_INPUT && keys[input];
                       });
}

std::string Game::KeyFor(game::ControlAction action) const
{
    for (const int input : m_settings.controls.Keys(action))
    {
        switch (input)
        {
        case game::NO_INPUT:
            break;
        case game::MOUSE_INPUT + SDL_BUTTON_LEFT:
            return "LMB";
        case game::MOUSE_INPUT + SDL_BUTTON_MIDDLE:
            return "MMB";
        case game::MOUSE_INPUT + SDL_BUTTON_RIGHT:
            return "RMB";
        default:
            return InputName(input);
        }
    }
    return {};
}

std::string Game::HudHint() const
{
    std::string hint;
    const auto add = [&](game::ControlAction action, const char* what)
    {
        if (const std::string key = KeyFor(action); !key.empty())
        {
            hint += (hint.empty() ? "" : "  |  ") + key + ": " + what;
        }
    };
    add(game::ControlAction::LOADOUT, "loadout");
    if (!Practice())
    {
        add(game::ControlAction::SCOREBOARD, "scores");
        add(game::ControlAction::SCORE_LIST, "score list");
    }
    return hint;
}

void Game::FillSpawnPrompt(const sim::Tank& player)
{
    const auto named = [this](game::ControlAction action)
    {
        const auto& keys = m_settings.controls.Keys(action);
        const std::string key = InputName(keys[0] != game::NO_INPUT ? keys[0] : keys[1]);
        return key.empty() ? key : " (" + key + ")";
    };
    m_hud.notice = player.respawnTimer > 0.0f ? std::format("You can spawn in {:.0f} s", std::ceil(player.respawnTimer))
                                              : "Fire" + named(game::ControlAction::FIRE) + " to spawn";
    if (!m_mouseCaptured)
    {
        m_hud.notice = "Click to return to the game"; // the click that takes the mouse doesn't spawn
    }
    std::string chassis = player.chassis ? player.chassis->id : "?";
    if (chassis[0] >= 'a' && chassis[0] <= 'z')
    {
        chassis[0] = static_cast<char>(chassis[0] - 'a' + 'A'); // as the loadout screen has it
    }
    m_hud.noticeDetail = "Your tank: " + chassis;
    for (const sim::WeaponDef* w : player.weapons)
    {
        if (w)
        {
            m_hud.noticeDetail += ", " + w->name;
        }
    }
    m_hud.noticeDetail += ". Open the loadout screen" + named(game::ControlAction::LOADOUT) + " to change it.";
}

void Game::ControlsLearned()
{
    m_settings.controlsLearned = true;
    SaveSettings();
    if (const std::string key = KeyFor(game::ControlAction::HELP); !key.empty())
    {
        Notify(ui::MessageKind::INFO, key + " shows the controls again");
    }
}

void Game::FillControlsHelp()
{
    using enum game::ControlAction;
    m_hud.help = {};
    if (!m_controlsHelp.Open())
    {
        return;
    }
    const auto first = [this](game::ControlAction action)
    {
        const auto& keys = m_settings.controls.Keys(action);
        return InputName(keys[0] != game::NO_INPUT ? keys[0] : keys[1]);
    };
    const auto add = [this](const std::string& keys, const char* what, bool done = false)
    {
        if (!keys.empty()) // an action without a key can't be done
        {
            m_hud.help.rows.push_back({keys, what, done});
        }
    };
    std::string drive;
    for (const game::ControlAction action : {FORWARD, TURN_LEFT, REVERSE, TURN_RIGHT})
    {
        if (const std::string key = first(action); !key.empty())
        {
            drive += (drive.empty() ? "" : " ") + key;
        }
    }
    add(drive, "Drive and turn", m_controlsHelp.HasDriven());
    add("Mouse", "Aim the turret", m_controlsHelp.HasAimed());
    add(first(FIRE), "Fire", m_controlsHelp.HasFired());
    add(first(FIRE_ALT), "Fire the second weapon");
    add(first(ACTIVE), "Use your accessory");
    add(first(LOADOUT), "Change your tank");
    if (!Practice())
    {
        add(first(SCOREBOARD), "Scores (hold)");
    }
    if (m_session && !m_localServer)
    {
        add(first(CHAT), "Chat");
    }
    add("Esc", "Menu and settings");

    const std::string key = first(HELP);
    if (m_controlsHelp.Lesson())
    {
        m_hud.help.note = "Drive, aim and fire, and this goes away.";
        if (!key.empty())
        {
            m_hud.help.note += " " + key + " hides it now.";
        }
    }
    else
    {
        m_hud.help.note = key + " hides this.";
    }
}

void Game::SetFullscreen(bool on)
{
    if (browser::ACTIVE)
    {
        browser::SetFullscreen(on); // CheckBrowser sees what came of it
        return;
    }
    if (!SDL_SetWindowFullscreen(m_window, on))
    {
        TG_WARN("full screen: {}", SDL_GetError());
        return;
    }
    m_settings.fullscreen = on;
    RefreshSettings();
}

void Game::ApplyDisplay()
{
    if (m_settings.fullscreen && !browser::ACTIVE && !SDL_SetWindowFullscreen(m_window, true))
    {
        TG_WARN("full screen: {}", SDL_GetError());
    }
    m_vsync = m_renderer.SetVsync(m_settings.vsync);
}

void Game::RefreshSettings(const std::string& note)
{
    ui::SettingsState s;
    s.sensitivity = std::format("{:.2f}", m_settings.mouseSensitivity);
    s.fieldOfView = std::format("{:.0f}", m_settings.fieldOfView);
    s.invertMouse = m_settings.invertMouse;
    s.fullscreen = m_settings.fullscreen;
    s.vsync = m_vsync;
    s.vsyncChoice = m_settings.vsync || !m_vsync; // asked for off and still on: this window can't
    s.logFolder = !browser::ACTIVE;
    s.logFile = log::File().empty() ? "No log file: its folder can't be written." : PathText(log::File());
    s.note = note;
    for (const game::ControlInfo& c : game::ControlList())
    {
        ui::SettingsKeyRow row;
        row.action = c.action;
        row.name = std::string(c.name);
        for (std::size_t slot = 0; slot < game::KEYS_PER_ACTION; ++slot)
        {
            row.keys[slot] = InputName(m_settings.controls.Keys(c.action)[slot]);
        }
        s.keys.push_back(std::move(row));
    }
    m_ui.SetSettings(s);
}

void Game::HandleSettingsAction(const ui::UiAction& a)
{
    using Kind = ui::UiAction::Kind;
    std::string note;
    switch (a.kind)
    {
    case Kind::OPEN_SETTINGS:
        SetMouseCaptured(false);
        RefreshSettings();
        m_ui.ShowSettings();
        return;
    case Kind::SETTINGS_CLOSED:
        if (!m_ui.OverlayOpen() && InGame() && !m_options.autopilot)
        {
            SetMouseCaptured(true);
        }
        return;
    case Kind::ADJUST_SETTING:
        if (a.text == "sensitivity")
        {
            // Finer steps where they matter: 0.05 up to 1, then 0.1.
            const float now = m_settings.mouseSensitivity;
            const float step = now < (a.flag ? 0.99f : 1.01f) ? 0.05f : 0.1f;
            m_settings.mouseSensitivity = std::clamp(std::round((now + (a.flag ? step : -step)) * 20.0f) / 20.0f,
                                                     game::MIN_MOUSE_SENSITIVITY, game::MAX_MOUSE_SENSITIVITY);
        }
        else if (a.text == "fov")
        {
            m_settings.fieldOfView =
                std::clamp(std::round(m_settings.fieldOfView / 5.0f + (a.flag ? 1.0f : -1.0f)) * 5.0f,
                           game::MIN_FIELD_OF_VIEW, game::MAX_FIELD_OF_VIEW);
        }
        else if (a.text == "invert")
        {
            m_settings.invertMouse = !m_settings.invertMouse;
        }
        else if (a.text == "fullscreen")
        {
            SetFullscreen(!m_settings.fullscreen);
        }
        else if (a.text == "vsync")
        {
            m_settings.vsync = !m_vsync;
            m_vsync = m_renderer.SetVsync(m_settings.vsync);
            if (m_vsync && !m_settings.vsync)
            {
                note = "This display can't turn vertical sync off.";
            }
        }
        break;
    case Kind::BIND_KEY:
        if (const auto had = m_settings.controls.Bind(a.control, a.slot, a.input))
        {
            note = std::format("{} was \"{}\"{}", InputName(a.input), ControlName(*had),
                               KeyFor(*had).empty() ? ", which now has no key." : ".");
        }
        break;
    case Kind::OPEN_LOGS:
        if (!OpenFolder(log::File().parent_path()))
        {
            note = "Couldn't open the folder.";
        }
        break;
    case Kind::RESET_CONTROLS:
        m_settings.controls = {};
        m_settings.mouseSensitivity = game::ClientSettings{}.mouseSensitivity;
        m_settings.invertMouse = false;
        note = "The usual controls are back.";
        break;
    default:
        return;
    }
    RefreshSettings(note);
    SaveSettings();
}

} // namespace tg::client
