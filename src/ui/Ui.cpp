#include "ui/Ui.h"

#include "core/Log.h"
#include "render/Renderer.h"

#include <RmlUi/Core.h>
#include <RmlUi_Platform_SDL.h>
#include <RmlUi_Renderer_SDL_GPU.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace tg::ui {

namespace {

// Rows bound into the documents (plain strings so RCSS can use them directly).
struct OptionRow {
    Rml::String id;
    Rml::String name;
    Rml::String detail;
    bool selected = false;
};
struct WeaponRow {
    Rml::String name;
    Rml::String color; // rgb(...) for the bar fill
    Rml::String fill = "0%"; // width, e.g. "42%"
    Rml::String ammo;         // round count, or "" for unlimited
    Rml::String ammoFill = "0%";
    bool hasAmmo = false;
    bool usable = true;
    bool held = false;
};
struct TeamRow {
    Rml::String name;
    Rml::String color;
    int score = 0;
    bool mine = false;
    Rml::String flag;
};
struct ScoreRow {
    Rml::String name;
    Rml::String team;
    Rml::String color;
    int score = 0, kills = 0, deaths = 0, captures = 0;
    bool me = false;
    bool carrier = false;
    bool alive = true;
};
struct MessageRow {
    Rml::String text;
    Rml::String kind; // info, good, bad
    float age = 0.0f;
    float opacity = 1.0f;
};

// The SDL system interface, with RmlUi's log sent to ours.
class SystemInterface final : public SystemInterface_SDL {
public:
    using SystemInterface_SDL::SystemInterface_SDL;
    bool LogMessage(Rml::Log::Type type, const Rml::String& message) override
    {
        switch (type) {
        case Rml::Log::LT_ERROR:
        case Rml::Log::LT_ASSERT:
            TG_ERROR("ui: {}", message);
            break;
        case Rml::Log::LT_WARNING:
            TG_WARN("ui: {}", message);
            break;
        case Rml::Log::LT_INFO:
            TG_DEBUG("ui: {}", message);
            break;
        default:
            break;
        }
        return true;
    }
};

constexpr float kMessageLifetime = 6.0f;
constexpr std::size_t kMaxMessages = 6;
constexpr float kReferenceHeight = 720.0f; // 1 dp = 1 px at this height

std::vector<OptionRow> toRows(const std::vector<game::LoadoutOption>& options)
{
    std::vector<OptionRow> rows;
    rows.reserve(options.size());
    for (const auto& o : options)
        rows.push_back({o.id, o.name, o.detail, o.selected});
    return rows;
}

Rml::String percent(float fraction)
{
    return std::format("{:.1f}%", std::clamp(fraction, 0.0f, 1.0f) * 100.0f);
}

Rml::String cssColor(const glm::vec3& c)
{
    auto byte = [](float v) { return static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 255.0f); };
    return std::format("rgb({}, {}, {})", byte(c.r), byte(c.g), byte(c.b));
}

} // namespace

struct Ui::Impl {
    render::Renderer* renderer = nullptr;
    SDL_Window* window = nullptr;
    const sim::Defs* defs = nullptr;
    std::unique_ptr<SystemInterface> system;
    std::unique_ptr<RenderInterface_SDL_GPU> render;
    bool initialised = false;
    Rml::Context* context = nullptr;
    Rml::ElementDocument* hudDoc = nullptr;
    Rml::ElementDocument* loadoutDoc = nullptr;

    // HUD model.
    Rml::DataModelHandle hudModel;
    bool hudVisible = false;
    Rml::String hpText, hpFill = "0%", chargeText, chargeFill = "0%";
    std::vector<WeaponRow> weapons;
    Rml::String activeName, activeState;
    bool activeOn = false;
    Rml::String notice, hint;
    std::vector<MessageRow> messages;
    Rml::String modeName, goal, clock, standing, banner, bannerSub;
    std::vector<TeamRow> teams;
    std::vector<ScoreRow> board;
    std::vector<ScoreRow> side;
    bool sideVisible = false;
    bool boardVisible = false, showCaptures = false, showTeams = false;

    // Loadout model.
    Rml::DataModelHandle loadoutModel;
    std::unique_ptr<game::LoadoutEditor> editor;
    std::vector<OptionRow> chassis, mains, alts, passives, actives, presets;
    Rml::String slots, problem, applyNote;
    std::optional<sim::Loadout> choice;

    void refreshLoadout()
    {
        chassis = toRows(editor->chassisOptions());
        mains = toRows(editor->mainOptions());
        alts = toRows(editor->altOptions());
        passives = toRows(editor->passiveOptions());
        actives = toRows(editor->activeOptions());
        presets = toRows(editor->presetOptions());
        slots = editor->slotSummary();
        problem = editor->problem();
        loadoutModel.DirtyAllVariables();
    }

    void resize()
    {
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window, &w, &h);
        context->SetDimensions({w, h});
        context->SetDensityIndependentPixelRatio(std::max(1.0f, static_cast<float>(h) / kReferenceHeight));
    }

    bool bindHud()
    {
        Rml::DataModelConstructor c = context->CreateDataModel("hud");
        if (!c)
            return false;
        if (auto s = c.RegisterStruct<WeaponRow>()) {
            s.RegisterMember("name", &WeaponRow::name);
            s.RegisterMember("color", &WeaponRow::color);
            s.RegisterMember("fill", &WeaponRow::fill);
            s.RegisterMember("ammo", &WeaponRow::ammo);
            s.RegisterMember("ammo_fill", &WeaponRow::ammoFill);
            s.RegisterMember("has_ammo", &WeaponRow::hasAmmo);
            s.RegisterMember("usable", &WeaponRow::usable);
            s.RegisterMember("held", &WeaponRow::held);
        }
        c.RegisterArray<std::vector<WeaponRow>>();
        if (auto s = c.RegisterStruct<MessageRow>()) {
            s.RegisterMember("text", &MessageRow::text);
            s.RegisterMember("kind", &MessageRow::kind);
            s.RegisterMember("opacity", &MessageRow::opacity);
        }
        c.RegisterArray<std::vector<MessageRow>>();
        if (auto s = c.RegisterStruct<TeamRow>()) {
            s.RegisterMember("name", &TeamRow::name);
            s.RegisterMember("color", &TeamRow::color);
            s.RegisterMember("score", &TeamRow::score);
            s.RegisterMember("mine", &TeamRow::mine);
            s.RegisterMember("flag", &TeamRow::flag);
        }
        c.RegisterArray<std::vector<TeamRow>>();
        if (auto s = c.RegisterStruct<ScoreRow>()) {
            s.RegisterMember("name", &ScoreRow::name);
            s.RegisterMember("team", &ScoreRow::team);
            s.RegisterMember("color", &ScoreRow::color);
            s.RegisterMember("score", &ScoreRow::score);
            s.RegisterMember("kills", &ScoreRow::kills);
            s.RegisterMember("deaths", &ScoreRow::deaths);
            s.RegisterMember("captures", &ScoreRow::captures);
            s.RegisterMember("me", &ScoreRow::me);
            s.RegisterMember("carrier", &ScoreRow::carrier);
            s.RegisterMember("alive", &ScoreRow::alive);
        }
        c.RegisterArray<std::vector<ScoreRow>>();
        c.Bind("mode_name", &modeName);
        c.Bind("goal", &goal);
        c.Bind("clock", &clock);
        c.Bind("standing", &standing);
        c.Bind("banner", &banner);
        c.Bind("banner_sub", &bannerSub);
        c.Bind("teams", &teams);
        c.Bind("board", &board);
        c.Bind("board_visible", &boardVisible);
        c.Bind("side", &side);
        c.Bind("side_visible", &sideVisible);
        c.Bind("show_captures", &showCaptures);
        c.Bind("show_teams", &showTeams);
        c.Bind("visible", &hudVisible);
        c.Bind("hp_text", &hpText);
        c.Bind("hp_fill", &hpFill);
        c.Bind("charge_text", &chargeText);
        c.Bind("charge_fill", &chargeFill);
        c.Bind("weapons", &weapons);
        c.Bind("active_name", &activeName);
        c.Bind("active_state", &activeState);
        c.Bind("active_on", &activeOn);
        c.Bind("notice", &notice);
        c.Bind("hint", &hint);
        c.Bind("messages", &messages);
        hudModel = c.GetModelHandle();
        return true;
    }

    bool bindLoadout()
    {
        Rml::DataModelConstructor c = context->CreateDataModel("loadout");
        if (!c)
            return false;
        if (auto s = c.RegisterStruct<OptionRow>()) {
            s.RegisterMember("id", &OptionRow::id);
            s.RegisterMember("name", &OptionRow::name);
            s.RegisterMember("detail", &OptionRow::detail);
            s.RegisterMember("selected", &OptionRow::selected);
        }
        c.RegisterArray<std::vector<OptionRow>>();
        c.Bind("chassis", &chassis);
        c.Bind("mains", &mains);
        c.Bind("alts", &alts);
        c.Bind("passives", &passives);
        c.Bind("actives", &actives);
        c.Bind("presets", &presets);
        c.Bind("slots", &slots);
        c.Bind("problem", &problem);
        c.Bind("apply_note", &applyNote);
        // pick('main', id) and friends.
        c.BindEventCallback("pick", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
            if (args.size() < 2 || !editor)
                return;
            const Rml::String kind = args[0].Get<Rml::String>();
            const Rml::String id = args[1].Get<Rml::String>();
            if (kind == "chassis")
                editor->setChassis(id);
            else if (kind == "main")
                editor->setMain(id);
            else if (kind == "alt")
                editor->setAlt(id);
            else if (kind == "passive")
                editor->togglePassive(id);
            else if (kind == "active")
                editor->setActive(id);
            else if (kind == "preset")
                editor->applyPreset(id);
            refreshLoadout();
        });
        c.BindEventCallback("deploy", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            if (editor && editor->problem().empty()) {
                choice = editor->loadout();
                loadoutDoc->Hide();
            }
        });
        c.BindEventCallback("cancel", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            loadoutDoc->Hide();
        });
        loadoutModel = c.GetModelHandle();
        return true;
    }
};

Ui::Ui() : m(std::make_unique<Impl>()) {}
Ui::~Ui()
{
    shutdown();
}

bool Ui::init(render::Renderer& renderer, const std::filesystem::path& dataDir, const sim::Defs& defs,
              std::string* error)
{
    m->renderer = &renderer;
    m->window = renderer.window();
    m->defs = &defs;
    m->system = std::make_unique<SystemInterface>(m->window);
    m->render = std::make_unique<RenderInterface_SDL_GPU>(renderer.device(), m->window);
    Rml::SetSystemInterface(m->system.get());
    Rml::SetRenderInterface(m->render.get());
    if (!Rml::Initialise()) {
        *error = "RmlUi failed to initialise";
        return false;
    }
    m->initialised = true;

    const std::filesystem::path uiDir = dataDir / "ui";
    for (const char* font : {"LatoLatin-Regular.ttf", "LatoLatin-Bold.ttf"})
        if (!Rml::LoadFontFace((uiDir / "fonts" / font).generic_string())) {
            *error = std::string("cannot load font ") + font;
            return false;
        }

    m->context = Rml::CreateContext("main", {1280, 720});
    if (!m->context || !m->bindHud() || !m->bindLoadout()) {
        *error = "cannot create the UI context";
        return false;
    }
    m->resize();
    m->hudDoc = m->context->LoadDocument((uiDir / "hud.rml").generic_string());
    m->loadoutDoc = m->context->LoadDocument((uiDir / "loadout.rml").generic_string());
    if (!m->hudDoc || !m->loadoutDoc) {
        *error = "cannot load data/ui/hud.rml or loadout.rml";
        return false;
    }
    m->hudDoc->Show();

    renderer.setUiLayer([this](SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, std::uint32_t w, std::uint32_t h) {
        m->render->BeginFrame(cmd, target, w, h);
        m->context->Render();
        m->render->EndFrame();
    });
    return true;
}

void Ui::shutdown()
{
    if (!m->initialised)
        return;
    if (m->renderer)
        m->renderer->setUiLayer({});
    Rml::Shutdown();
    m->render->Shutdown();
    m->render.reset();
    m->system.reset();
    m->context = nullptr;
    m->initialised = false;
}

bool Ui::handleEvent(SDL_Event& event)
{
    if (!m->context)
        return false;
    if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED)
        m->resize();
    // While the HUD is all that's shown, the game keeps the mouse and keys.
    if (!loadoutOpen())
        return false;
    if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE) {
        closeLoadout();
        return true;
    }
    RmlSDL::InputEventHandler(m->context, m->window, event);
    switch (event.type) {
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_TEXT_INPUT:
        return true;
    default:
        return false;
    }
}

void Ui::update(float dt, const HudState& hud)
{
    if (!m->context)
        return;
    m->hudVisible = hud.visible;
    m->hpText = std::format("{:.0f}", std::max(0.0f, hud.hitPoints));
    m->hpFill = percent(hud.hitPoints / hud.maxHitPoints);
    m->chargeText = std::format("{:.0f}", hud.charge);
    m->chargeFill = percent(hud.charge / hud.capacitor);
    m->weapons.clear();
    for (const HudWeapon& w : hud.weapons) {
        WeaponRow row;
        row.name = w.name;
        row.color = cssColor(w.held ? glm::vec3(0.5f, 0.8f, 1.0f) : w.color);
        row.fill = percent(w.ready);
        row.hasAmmo = w.ammo >= 0;
        if (row.hasAmmo) {
            row.ammo = std::format("{}", w.ammo);
            row.ammoFill = percent(w.maxAmmo > 0 ? static_cast<float>(w.ammo) / static_cast<float>(w.maxAmmo) : 0.0f);
        }
        row.usable = w.usable;
        row.held = w.held;
        m->weapons.push_back(std::move(row));
    }
    m->activeName = hud.activeName;
    m->activeState = hud.activeState;
    m->activeOn = hud.activeOn;
    m->notice = hud.notice;
    m->hint = hud.hint;

    const HudMatch& match = hud.match;
    m->modeName = match.mode;
    m->goal = match.goal;
    m->clock = match.clock;
    m->standing = match.standing;
    m->banner = match.banner;
    m->bannerSub = match.bannerSub;
    m->boardVisible = match.scoreboard;
    m->showCaptures = match.showCaptures;
    m->showTeams = !match.teams.empty();
    m->teams.clear();
    for (const HudTeam& t : match.teams)
        m->teams.push_back({t.name, cssColor(t.color), t.score, t.mine, t.flag});
    auto toRow = [](const HudScoreRow& r) {
        return ScoreRow{r.name,   r.team, cssColor(r.color), r.score, r.kills, r.deaths, r.captures, r.me, r.carrier,
                        r.alive};
    };
    m->board.clear();
    for (const HudScoreRow& r : match.rows)
        m->board.push_back(toRow(r));
    m->sideVisible = match.sideList && !match.scoreboard;
    m->side.clear();
    for (const HudScoreRow& r : match.side)
        m->side.push_back(toRow(r));

    for (MessageRow& msg : m->messages) {
        msg.age += dt;
        msg.opacity = std::clamp((kMessageLifetime - msg.age) / 1.0f, 0.0f, 1.0f);
    }
    std::erase_if(m->messages, [](const MessageRow& msg) { return msg.age >= kMessageLifetime; });
    m->hudModel.DirtyAllVariables();
    m->context->Update();
}

void Ui::pushMessage(std::string text, MessageKind kind)
{
    const char* k = kind == MessageKind::Good ? "good" : kind == MessageKind::Bad ? "bad" : "info";
    m->messages.push_back({std::move(text), k});
    if (m->messages.size() > kMaxMessages)
        m->messages.erase(m->messages.begin());
}

void Ui::openLoadout(const sim::Loadout& current, std::string applyNote)
{
    if (!m->loadoutDoc)
        return;
    m->editor = std::make_unique<game::LoadoutEditor>(*m->defs, current);
    m->applyNote = std::move(applyNote);
    m->refreshLoadout();
    m->loadoutDoc->Show(Rml::ModalFlag::Modal);
}

void Ui::closeLoadout()
{
    if (m->loadoutDoc)
        m->loadoutDoc->Hide();
}

bool Ui::loadoutOpen() const
{
    return m->loadoutDoc && m->loadoutDoc->IsVisible();
}

std::optional<sim::Loadout> Ui::takeLoadoutChoice()
{
    return std::exchange(m->choice, std::nullopt);
}

} // namespace tg::ui
