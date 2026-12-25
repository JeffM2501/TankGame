#include "ui/Ui.h"

#include "core/Log.h"
#include "render/Renderer.h"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi_Platform_SDL.h>
#include <RmlUi_Renderer_SDL_GPU.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>
#include <functional>
#include <optional>
#include <utility>

namespace tg::ui {

namespace {

// Rows bound into the documents (plain strings so RCSS can use them directly).
struct OptionRow {
    Rml::String id;
    Rml::String name;
    Rml::String detail;
    bool selected = false;
    bool operator==(const OptionRow&) const = default;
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
    bool operator==(const WeaponRow&) const = default;
};
struct PerfRowModel {
    Rml::String name;
    Rml::String average, worst; // "1.23"
    Rml::String fill = "0%";    // the average against the frame budget
    bool gpu = false;
    bool over = false; // the worst frame overran the budget
    bool operator==(const PerfRowModel&) const = default;
};
struct TeamRow {
    Rml::String name;
    Rml::String color;
    int score = 0;
    bool mine = false;
    Rml::String flag;
    bool operator==(const TeamRow&) const = default;
};
struct ScoreRow {
    Rml::String name;
    Rml::String tier, tierColor;
    Rml::String team;
    Rml::String color;
    int score = 0, kills = 0, deaths = 0, captures = 0;
    bool me = false;
    bool carrier = false;
    bool alive = true;
    bool operator==(const ScoreRow&) const = default;
};
struct StatsLineModel {
    Rml::String label, value;
};
struct LeaderRowModel {
    Rml::String place; // as text: RmlUi variants don't hold 64-bit integers everywhere
    Rml::String name, tier, tierColor;
    int rating = 0, matches = 0, wins = 0;
    bool mine = false;
};
struct FriendRowModel {
    std::int64_t id = 0;
    Rml::String name, status;
    bool online = false;
    int unread = 0;
};
struct PersonRowModel {
    std::int64_t id = 0;
    Rml::String name;
};
struct FriendLineModel {
    Rml::String who, text;
    bool mine = false, system = false;
};
struct ServerRowModel {
    int index = 0;
    Rml::String name, detail;
    bool official = false;
};
struct RoomRowModel {
    int id = 0;
    Rml::String name, detail, players;
    bool mine = false, permanent = true, full = false;
};
struct ModeRowModel {
    Rml::String id, name;
};
struct ScriptRowModel {
    Rml::String id, name;
    bool selected = false;
};
struct ChatRow {
    Rml::String who, whoColor, text, textColor;
    float age = 0.0f;
    float opacity = 1.0f;
    bool operator==(const ChatRow&) const = default;
};
struct MessageRow {
    Rml::String text;
    Rml::String kind; // info, good, bad
    float age = 0.0f;
    float opacity = 1.0f;
    bool operator==(const MessageRow&) const = default;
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
constexpr float kChatLifetime = 12.0f;
constexpr std::size_t kMaxChatRows = 12;  // shown while the chat line is open
constexpr std::size_t kChatRowsShown = 6; // otherwise, the newest ones, fading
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
    Rml::ElementDocument* menuDoc = nullptr;
    Rml::ElementDocument* chatDoc = nullptr;
    std::vector<ChatRow> chat;
    bool chatShowAll = false;
    std::optional<std::string> chatLine;
    Rml::ElementDocument* gameMenuDoc = nullptr;
    Rml::ElementDocument* roomsDoc = nullptr;
    std::vector<UiAction> actions;

    // Main menu model.
    Rml::DataModelHandle menuModel;
    Rml::String menuName, menuAddress, offlineMap, offlineMode, menuStatus;
    std::vector<Rml::String> recent, menuMaps;
    bool menuStatusBad = false, menuBusy = false, menuNoAuth = false;
    std::vector<ServerRowModel> menuServers;
    Rml::String serversNote;
    // The account strip.
    bool accountEnabled = false, accountNoteBad = false, accountWaiting = false;
    Rml::String accountName, accountNote;
    std::vector<Rml::String> accountProviders;

    // In-game menu model.
    Rml::DataModelHandle gameMenuModel;
    Rml::String where;
    bool online = false, inLobby = false;

    // Room browser model.
    // The friends window.
    Rml::ElementDocument* friendsDoc = nullptr;
    Rml::DataModelHandle friendsModel;
    bool friendsConnected = false, appearOffline = false, friendsNoteBad = false, friendsAvailable = false;
    std::vector<FriendRowModel> friendRows;
    std::vector<PersonRowModel> incomingRows, outgoingRows, blockedRows;
    std::vector<FriendLineModel> conversation;
    std::int64_t selectedFriend = 0;
    Rml::String selectedName, selectedStatus, friendsNote, addName, say;
    bool scrollConversation = false;

    void sendFriendChat()
    {
        if (selectedFriend == 0 || say.empty())
            return;
        UiAction a;
        a.kind = UiAction::Kind::FriendSend;
        a.accountId = selectedFriend;
        a.text = say;
        actions.push_back(std::move(a));
        say.clear();
        friendsModel.DirtyVariable("say");
    }

    void addFriend()
    {
        if (addName.empty())
            return;
        UiAction a;
        a.kind = UiAction::Kind::FriendAdd;
        a.name = addName;
        actions.push_back(std::move(a));
        addName.clear();
        friendsModel.DirtyVariable("add_name");
    }

    bool bindFriends()
    {
        Rml::DataModelConstructor c = context->CreateDataModel("friends");
        if (!c)
            return false;
        if (auto s = c.RegisterStruct<FriendRowModel>()) {
            s.RegisterMember("id", &FriendRowModel::id);
            s.RegisterMember("name", &FriendRowModel::name);
            s.RegisterMember("status", &FriendRowModel::status);
            s.RegisterMember("online", &FriendRowModel::online);
            s.RegisterMember("unread", &FriendRowModel::unread);
        }
        c.RegisterArray<std::vector<FriendRowModel>>();
        if (auto s = c.RegisterStruct<PersonRowModel>()) {
            s.RegisterMember("id", &PersonRowModel::id);
            s.RegisterMember("name", &PersonRowModel::name);
        }
        c.RegisterArray<std::vector<PersonRowModel>>();
        if (auto s = c.RegisterStruct<FriendLineModel>()) {
            s.RegisterMember("who", &FriendLineModel::who);
            s.RegisterMember("text", &FriendLineModel::text);
            s.RegisterMember("mine", &FriendLineModel::mine);
            s.RegisterMember("system", &FriendLineModel::system);
        }
        c.RegisterArray<std::vector<FriendLineModel>>();
        c.Bind("connected", &friendsConnected);
        c.Bind("appear_offline", &appearOffline);
        c.Bind("friends", &friendRows);
        c.Bind("incoming", &incomingRows);
        c.Bind("outgoing", &outgoingRows);
        c.Bind("blocked", &blockedRows);
        c.Bind("selected", &selectedFriend);
        c.Bind("selected_name", &selectedName);
        c.Bind("selected_status", &selectedStatus);
        c.Bind("conversation", &conversation);
        c.Bind("note", &friendsNote);
        c.Bind("note_bad", &friendsNoteBad);
        c.Bind("add_name", &addName);
        c.Bind("say", &say);
        const auto withId = [this](UiAction::Kind kind) {
            return [this, kind](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
                if (args.empty())
                    return;
                UiAction a;
                a.kind = kind;
                a.accountId = args[0].Get<std::int64_t>();
                if (a.accountId != 0)
                    actions.push_back(std::move(a));
            };
        };
        c.BindEventCallback("accept", withId(UiAction::Kind::FriendAccept));
        c.BindEventCallback("decline", withId(UiAction::Kind::FriendDecline));
        c.BindEventCallback("select", withId(UiAction::Kind::FriendSelect));
        c.BindEventCallback("unfriend", withId(UiAction::Kind::FriendRemove));
        c.BindEventCallback("block", withId(UiAction::Kind::FriendBlock));
        c.BindEventCallback("unblock", withId(UiAction::Kind::FriendUnblock));
        c.BindEventCallback("add", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { addFriend(); });
        c.BindEventCallback("add_on_enter", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
            if (!args.empty() && args[0].Get<bool>())
                addFriend();
        });
        c.BindEventCallback("send", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            sendFriendChat();
        });
        c.BindEventCallback("send_on_enter", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
            if (!args.empty() && args[0].Get<bool>())
                sendFriendChat();
        });
        c.BindEventCallback("toggle_offline", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            UiAction a;
            a.kind = UiAction::Kind::FriendAppearOffline;
            a.flag = appearOffline;
            actions.push_back(std::move(a));
        });
        c.BindEventCallback("close", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            friendsDoc->Hide();
            act(UiAction::Kind::FriendsClosed);
        });
        friendsModel = c.GetModelHandle();
        return true;
    }

    // The stats window.
    Rml::ElementDocument* statsDoc = nullptr;
    Rml::DataModelHandle statsModel;
    bool statsLoading = false, hasMine = false, statsNoteBad = false, statsAvailable = false;
    Rml::String graphics = "High"; // the in-game menu's Graphics button
    bool fxBloom = true, fxFxaa = true, fxSsao = true, fxLights = true, fxDecals = true; // its effect switches
    int volMaster = 80, volEffects = 100, volEngines = 100, volInterface = 100;         // and volumes (%)
    std::vector<Rml::String> seasons;
    Rml::String season, seasonInfo, tierName, tierColor, headline, placement, statsNote;
    std::vector<StatsLineModel> mine;
    std::vector<LeaderRowModel> leaders;

    bool bindStats()
    {
        Rml::DataModelConstructor c = context->CreateDataModel("stats");
        if (!c)
            return false;
        if (auto s = c.RegisterStruct<StatsLineModel>()) {
            s.RegisterMember("label", &StatsLineModel::label);
            s.RegisterMember("value", &StatsLineModel::value);
        }
        c.RegisterArray<std::vector<StatsLineModel>>();
        if (auto s = c.RegisterStruct<LeaderRowModel>()) {
            s.RegisterMember("place", &LeaderRowModel::place);
            s.RegisterMember("name", &LeaderRowModel::name);
            s.RegisterMember("tier", &LeaderRowModel::tier);
            s.RegisterMember("tier_color", &LeaderRowModel::tierColor);
            s.RegisterMember("rating", &LeaderRowModel::rating);
            s.RegisterMember("matches", &LeaderRowModel::matches);
            s.RegisterMember("wins", &LeaderRowModel::wins);
            s.RegisterMember("mine", &LeaderRowModel::mine);
        }
        c.RegisterArray<std::vector<LeaderRowModel>>();
        c.RegisterArray<std::vector<Rml::String>>();
        c.Bind("loading", &statsLoading);
        c.Bind("seasons", &seasons);
        c.Bind("season", &season);
        c.Bind("season_info", &seasonInfo);
        c.Bind("has_mine", &hasMine);
        c.Bind("tier_name", &tierName);
        c.Bind("tier_color", &tierColor);
        c.Bind("headline", &headline);
        c.Bind("placement", &placement);
        c.Bind("mine", &mine);
        c.Bind("leaders", &leaders);
        c.Bind("note", &statsNote);
        c.Bind("note_bad", &statsNoteBad);
        c.BindEventCallback("pick_season", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
            if (args.empty())
                return;
            UiAction a;
            a.kind = UiAction::Kind::StatsSeason;
            a.text = args[0].Get<Rml::String>();
            actions.push_back(std::move(a));
        });
        c.BindEventCallback("close", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            statsDoc->Hide();
            act(UiAction::Kind::StatsClosed);
        });
        statsModel = c.GetModelHandle();
        return true;
    }

    Rml::DataModelHandle roomsModel;
    Rml::String server, roomProblem;
    bool roomsInLobby = true, canCreate = false, creating = false;
    std::vector<RoomRowModel> rooms;
    std::vector<Rml::String> roomMaps;
    std::vector<ModeRowModel> roomModes;
    std::vector<ScriptRowModel> roomScripts;
    int maxBots = 0;
    Rml::String suggestedName;
    Rml::String fName, fMap, fMode, fFriendlyFire = "no", fBots = "4", fSkill = "1", fScore, fMinutes;

    // HUD model.
    Rml::DataModelHandle hudModel;
    bool hudVisible = false;
    Rml::String hpText, hpFill = "0%", chargeText, chargeFill = "0%";
    std::vector<WeaponRow> weapons;
    Rml::String activeName, activeState;
    bool activeOn = false;
    Rml::String notice, hint;
    bool perfVisible = false;
    Rml::String perfSummary;
    std::vector<Rml::String> perfNotes;
    std::vector<PerfRowModel> perfRows;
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

    // HUD variables are compared with what was last shown each frame, and
    // only those that changed are marked dirty: re-evaluating every binding
    // (both score lists, the weapons...) each frame cost over a millisecond.
    std::vector<std::function<void()>> hudTrackers;
    template <class T>
    void bindHudVar(Rml::DataModelConstructor& c, const char* name, T* value)
    {
        c.Bind(name, value);
        hudTrackers.push_back([this, name, value, last = std::optional<T>()]() mutable {
            if (last && *last == *value)
                return;
            last = *value;
            hudModel.DirtyVariable(name);
        });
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
            s.RegisterMember("tier", &ScoreRow::tier);
            s.RegisterMember("tier_color", &ScoreRow::tierColor);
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
        bindHudVar(c, "mode_name", &modeName);
        bindHudVar(c, "goal", &goal);
        bindHudVar(c, "clock", &clock);
        bindHudVar(c, "standing", &standing);
        bindHudVar(c, "banner", &banner);
        bindHudVar(c, "banner_sub", &bannerSub);
        bindHudVar(c, "teams", &teams);
        bindHudVar(c, "board", &board);
        bindHudVar(c, "board_visible", &boardVisible);
        bindHudVar(c, "side", &side);
        bindHudVar(c, "side_visible", &sideVisible);
        bindHudVar(c, "show_captures", &showCaptures);
        bindHudVar(c, "show_teams", &showTeams);
        bindHudVar(c, "visible", &hudVisible);
        bindHudVar(c, "hp_text", &hpText);
        bindHudVar(c, "hp_fill", &hpFill);
        bindHudVar(c, "charge_text", &chargeText);
        bindHudVar(c, "charge_fill", &chargeFill);
        bindHudVar(c, "weapons", &weapons);
        bindHudVar(c, "active_name", &activeName);
        bindHudVar(c, "active_state", &activeState);
        bindHudVar(c, "active_on", &activeOn);
        bindHudVar(c, "notice", &notice);
        bindHudVar(c, "hint", &hint);
        if (auto s = c.RegisterStruct<PerfRowModel>()) {
            s.RegisterMember("name", &PerfRowModel::name);
            s.RegisterMember("average", &PerfRowModel::average);
            s.RegisterMember("worst", &PerfRowModel::worst);
            s.RegisterMember("fill", &PerfRowModel::fill);
            s.RegisterMember("gpu", &PerfRowModel::gpu);
            s.RegisterMember("over", &PerfRowModel::over);
        }
        c.RegisterArray<std::vector<PerfRowModel>>();
        c.RegisterArray<std::vector<Rml::String>>(); // the overlay's notes (the first model to need it)
        bindHudVar(c, "perf_visible", &perfVisible);
        bindHudVar(c, "perf_summary", &perfSummary);
        bindHudVar(c, "perf_notes", &perfNotes);
        bindHudVar(c, "perf_rows", &perfRows);
        bindHudVar(c, "messages", &messages);
        if (auto s = c.RegisterStruct<ChatRow>()) {
            s.RegisterMember("who", &ChatRow::who);
            s.RegisterMember("who_color", &ChatRow::whoColor);
            s.RegisterMember("text", &ChatRow::text);
            s.RegisterMember("text_color", &ChatRow::textColor);
            s.RegisterMember("opacity", &ChatRow::opacity);
        }
        c.RegisterArray<std::vector<ChatRow>>();
        bindHudVar(c, "chat", &chat);
        bindHudVar(c, "chat_open", &chatShowAll);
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

    void act(UiAction::Kind kind)
    {
        UiAction a;
        a.kind = kind;
        actions.push_back(std::move(a));
    }

    void connectFromMenu()
    {
        if (menuBusy || menuAddress.empty())
            return;
        UiAction a;
        a.kind = UiAction::Kind::Connect;
        a.name = menuName;
        a.address = menuAddress;
        a.noAuth = menuNoAuth;
        actions.push_back(std::move(a));
    }

    bool bindMenu()
    {
        Rml::DataModelConstructor c = context->CreateDataModel("menu");
        if (!c)
            return false;
        c.RegisterArray<std::vector<Rml::String>>();
        if (auto s = c.RegisterStruct<ServerRowModel>()) {
            s.RegisterMember("index", &ServerRowModel::index);
            s.RegisterMember("name", &ServerRowModel::name);
            s.RegisterMember("detail", &ServerRowModel::detail);
            s.RegisterMember("official", &ServerRowModel::official);
        }
        c.RegisterArray<std::vector<ServerRowModel>>();
        c.Bind("servers", &menuServers);
        c.Bind("servers_note", &serversNote);
        c.Bind("no_auth", &menuNoAuth);
        c.BindEventCallback("join_listed", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
            if (menuBusy || args.empty())
                return;
            UiAction a;
            a.kind = UiAction::Kind::JoinListed;
            a.name = menuName;
            a.serverIndex = static_cast<std::size_t>(args[0].Get<int>());
            actions.push_back(std::move(a));
        });
        c.BindEventCallback("refresh_servers", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            act(UiAction::Kind::RefreshServers);
        });
        c.Bind("name", &menuName);
        c.Bind("address", &menuAddress);
        c.Bind("recent", &recent);
        c.Bind("maps", &menuMaps);
        c.Bind("offline_map", &offlineMap);
        c.Bind("offline_mode", &offlineMode);
        c.Bind("status", &menuStatus);
        c.Bind("status_bad", &menuStatusBad);
        c.Bind("busy", &menuBusy);
        c.Bind("account_enabled", &accountEnabled);
        c.Bind("stats_available", &statsAvailable);
        c.Bind("account_name", &accountName);
        c.Bind("account_note", &accountNote);
        c.Bind("account_note_bad", &accountNoteBad);
        c.Bind("account_waiting", &accountWaiting);
        c.Bind("providers", &accountProviders);
        c.BindEventCallback("sign_in", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
            if (args.empty())
                return;
            UiAction a;
            a.kind = UiAction::Kind::SignIn;
            a.provider = args[0].Get<Rml::String>();
            actions.push_back(std::move(a));
        });
        c.BindEventCallback("sign_out", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            act(UiAction::Kind::SignOut);
        });
        c.BindEventCallback("open_friends", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            act(UiAction::Kind::OpenFriends);
        });
        c.BindEventCallback("open_stats", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            act(UiAction::Kind::OpenStats);
        });
        c.BindEventCallback("cancel_sign_in", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            act(UiAction::Kind::CancelSignIn);
        });
        c.BindEventCallback("connect", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            connectFromMenu();
        });
        c.BindEventCallback("pick_recent", [this](Rml::DataModelHandle h, Rml::Event&, const Rml::VariantList& args) {
            if (args.empty())
                return;
            menuAddress = args[0].Get<Rml::String>();
            h.DirtyVariable("address");
            connectFromMenu();
        });
        c.BindEventCallback("play_offline", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            if (menuBusy)
                return;
            UiAction a;
            a.kind = UiAction::Kind::PlayOffline;
            a.name = menuName;
            a.map = offlineMap;
            a.mode = offlineMode;
            actions.push_back(std::move(a));
        });
        c.BindEventCallback("quit", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            act(UiAction::Kind::Quit);
        });
        menuModel = c.GetModelHandle();
        return true;
    }

    bool bindGameMenu()
    {
        Rml::DataModelConstructor c = context->CreateDataModel("gamemenu");
        if (!c)
            return false;
        c.Bind("where", &where);
        c.Bind("online", &online);
        c.Bind("in_lobby", &inLobby);
        c.Bind("friends_available", &friendsAvailable);
        c.Bind("stats_available", &statsAvailable);
        c.Bind("graphics", &graphics);
        c.Bind("fx_bloom", &fxBloom);
        c.Bind("fx_fxaa", &fxFxaa);
        c.Bind("fx_ssao", &fxSsao);
        c.Bind("fx_lights", &fxLights);
        c.Bind("fx_decals", &fxDecals);
        c.Bind("vol_master", &volMaster);
        c.Bind("vol_effects", &volEffects);
        c.Bind("vol_engines", &volEngines);
        c.Bind("vol_interface", &volInterface);
        c.BindEventCallback("act", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
            if (args.empty())
                return;
            const Rml::String what = args[0].Get<Rml::String>();
            if (what == "graphics") {
                act(UiAction::Kind::CycleGraphics); // the menu stays open
                return;
            }
            if ((what == "louder" || what == "quieter") && args.size() > 1) {
                UiAction a;
                a.kind = UiAction::Kind::AdjustVolume;
                a.text = args[1].Get<Rml::String>();
                a.flag = what == "louder";
                actions.push_back(std::move(a)); // the menu stays open
                return;
            }
            if (what == "effect" && args.size() > 1) {
                UiAction a;
                a.kind = UiAction::Kind::ToggleEffect;
                a.text = args[1].Get<Rml::String>();
                actions.push_back(std::move(a)); // the menu stays open
                return;
            }
            gameMenuDoc->Hide();
            if (what == "resume")
                act(UiAction::Kind::Resume);
            else if (what == "rooms")
                act(UiAction::Kind::OpenRooms);
            else if (what == "friends")
                act(UiAction::Kind::OpenFriends);
            else if (what == "stats")
                act(UiAction::Kind::OpenStats);
            else if (what == "loadout")
                act(UiAction::Kind::OpenLoadout);
            else if (what == "leave")
                act(UiAction::Kind::LeaveRoom);
            else if (what == "main_menu")
                act(UiAction::Kind::MainMenu);
            else if (what == "quit")
                act(UiAction::Kind::Quit);
        });
        gameMenuModel = c.GetModelHandle();
        return true;
    }

    void startCreate()
    {
        creating = true;
        roomProblem.clear();
        if (fName.empty())
            fName = suggestedName;
        if (std::find(roomMaps.begin(), roomMaps.end(), fMap) == roomMaps.end())
            fMap = roomMaps.empty() ? Rml::String() : roomMaps.front();
        if (std::none_of(roomModes.begin(), roomModes.end(), [&](const ModeRowModel& m) { return m.id == fMode; }))
            fMode = roomModes.empty() ? Rml::String() : roomModes.front().id;
        roomsModel.DirtyAllVariables();
    }

    bool bindRooms()
    {
        Rml::DataModelConstructor c = context->CreateDataModel("rooms");
        if (!c)
            return false;
        // std::vector<Rml::String> is registered by bindMenu (types are shared by the context's models).
        if (auto s = c.RegisterStruct<RoomRowModel>()) {
            s.RegisterMember("id", &RoomRowModel::id);
            s.RegisterMember("name", &RoomRowModel::name);
            s.RegisterMember("detail", &RoomRowModel::detail);
            s.RegisterMember("players", &RoomRowModel::players);
            s.RegisterMember("mine", &RoomRowModel::mine);
            s.RegisterMember("permanent", &RoomRowModel::permanent);
            s.RegisterMember("full", &RoomRowModel::full);
        }
        c.RegisterArray<std::vector<RoomRowModel>>();
        if (auto s = c.RegisterStruct<ModeRowModel>()) {
            s.RegisterMember("id", &ModeRowModel::id);
            s.RegisterMember("name", &ModeRowModel::name);
        }
        c.RegisterArray<std::vector<ModeRowModel>>();
        if (auto s = c.RegisterStruct<ScriptRowModel>()) {
            s.RegisterMember("id", &ScriptRowModel::id);
            s.RegisterMember("name", &ScriptRowModel::name);
            s.RegisterMember("selected", &ScriptRowModel::selected);
        }
        c.RegisterArray<std::vector<ScriptRowModel>>();
        c.Bind("server", &server);
        c.Bind("problem", &roomProblem);
        c.Bind("in_lobby", &roomsInLobby);
        c.Bind("can_create", &canCreate);
        c.Bind("creating", &creating);
        c.Bind("rooms", &rooms);
        c.Bind("maps", &roomMaps);
        c.Bind("modes", &roomModes);
        c.Bind("scripts", &roomScripts);
        c.Bind("max_bots", &maxBots);
        c.Bind("f_name", &fName);
        c.Bind("f_map", &fMap);
        c.Bind("f_mode", &fMode);
        c.Bind("f_ff", &fFriendlyFire);
        c.Bind("f_bots", &fBots);
        c.Bind("f_skill", &fSkill);
        c.Bind("f_score", &fScore);
        c.Bind("f_minutes", &fMinutes);
        c.BindEventCallback("join", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
            if (args.empty())
                return;
            UiAction a;
            a.kind = UiAction::Kind::JoinRoom;
            a.roomId = static_cast<std::uint32_t>(args[0].Get<int>());
            actions.push_back(std::move(a));
        });
        c.BindEventCallback("leave", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            act(UiAction::Kind::LeaveRoom);
        });
        c.BindEventCallback("close", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            roomsDoc->Hide();
            act(UiAction::Kind::RoomsClosed);
        });
        c.BindEventCallback("start_create", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            startCreate();
        });
        c.BindEventCallback("cancel_create", [this](Rml::DataModelHandle h, Rml::Event&, const Rml::VariantList&) {
            creating = false;
            roomProblem.clear();
            h.DirtyAllVariables();
        });
        c.BindEventCallback("toggle_script", [this](Rml::DataModelHandle h, Rml::Event&, const Rml::VariantList& args) {
            if (args.empty())
                return;
            const Rml::String id = args[0].Get<Rml::String>();
            for (ScriptRowModel& s : roomScripts)
                if (s.id == id)
                    s.selected = !s.selected;
            h.DirtyVariable("scripts");
        });
        c.BindEventCallback("create", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            UiAction a;
            a.kind = UiAction::Kind::CreateRoom;
            CreateRoomForm& f = a.form;
            f.name = fName;
            f.map = fMap;
            f.mode = std::atoi(fMode.c_str());
            f.friendlyFire = fFriendlyFire == "yes";
            f.bots = fBots;
            f.scoreLimit = fScore;
            f.minutes = fMinutes;
            f.botSkill = std::atoi(fSkill.c_str());
            for (const ScriptRowModel& s : roomScripts)
                if (s.selected)
                    f.scripts.push_back(s.id);
            actions.push_back(std::move(a));
        });
        roomsModel = c.GetModelHandle();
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
    if (!m->context || !m->bindHud() || !m->bindLoadout() || !m->bindMenu() || !m->bindGameMenu() ||
        !m->bindRooms() || !m->bindFriends() || !m->bindStats()) {
        *error = "cannot create the UI context";
        return false;
    }
    m->resize();
    m->hudDoc = m->context->LoadDocument((uiDir / "hud.rml").generic_string());
    m->loadoutDoc = m->context->LoadDocument((uiDir / "loadout.rml").generic_string());
    m->menuDoc = m->context->LoadDocument((uiDir / "menu.rml").generic_string());
    m->gameMenuDoc = m->context->LoadDocument((uiDir / "gamemenu.rml").generic_string());
    m->roomsDoc = m->context->LoadDocument((uiDir / "rooms.rml").generic_string());
    m->chatDoc = m->context->LoadDocument((uiDir / "chat.rml").generic_string());
    m->friendsDoc = m->context->LoadDocument((uiDir / "friends.rml").generic_string());
    m->statsDoc = m->context->LoadDocument((uiDir / "stats.rml").generic_string());
    if (!m->hudDoc || !m->loadoutDoc || !m->menuDoc || !m->gameMenuDoc || !m->roomsDoc || !m->chatDoc ||
        !m->friendsDoc || !m->statsDoc) {
        *error = "cannot load the documents in data/ui/";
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
    if (!overlayOpen())
        return false;
    if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
        // Esc closes the top screen: the loadout, the create form, the room
        // browser, the in-game menu (the main menu stays).
        if (chatOpen() && (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER)) {
            if (auto* input = dynamic_cast<Rml::ElementFormControlInput*>(m->chatDoc->GetElementById("line")))
                m->chatLine = input->GetValue();
            closeChat();
            return true;
        }
        if (event.key.key == SDLK_ESCAPE) {
            if (chatOpen()) {
                closeChat();
            } else if (loadoutOpen()) {
                closeLoadout();
            } else if (statsOpen()) {
                hideStats();
                m->act(UiAction::Kind::StatsClosed);
            } else if (friendsOpen()) {
                hideFriends();
                m->act(UiAction::Kind::FriendsClosed);
            } else if (roomsOpen() && m->creating) {
                m->creating = false;
                m->roomProblem.clear();
                m->roomsModel.DirtyAllVariables();
            } else if (roomsOpen()) {
                hideRooms();
                m->act(UiAction::Kind::RoomsClosed);
            } else if (gameMenuOpen()) {
                hideGameMenu();
                m->act(UiAction::Kind::Resume);
            }
            return true;
        }
        if ((event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER) && mainMenuOpen() && !loadoutOpen() &&
            !friendsOpen() && !statsOpen()) {
            RmlSDL::InputEventHandler(m->context, m->window, event); // the field's last edit first
            m->connectFromMenu();
            return true;
        }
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
    m->perfVisible = hud.perf.visible;
    m->perfSummary = hud.perf.summary;
    m->perfNotes.assign(hud.perf.notes.begin(), hud.perf.notes.end());
    m->perfRows.clear();
    for (const HudPerfRow& r : hud.perf.rows)
        m->perfRows.push_back({r.name, std::format("{:.2f}", r.averageMs), std::format("{:.2f}", r.worstMs),
                               percent(static_cast<float>(r.averageMs / hud.perf.budgetMs)), r.gpu,
                               r.worstMs > hud.perf.budgetMs});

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
        return ScoreRow{r.name,
                        r.rankTier > 0 ? rankTierName(r.rankTier) : "",
                        cssColor(rankTierColor(r.rankTier)),
                        r.team,
                        cssColor(r.color),
                        r.score,
                        r.kills,
                        r.deaths,
                        r.captures,
                        r.me,
                        r.carrier,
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
    // Chat lines stay in the list (the open chat line shows them all) and fade from view.
    for (std::size_t i = 0; i < m->chat.size(); ++i) {
        ChatRow& row = m->chat[i];
        row.age += dt;
        const bool recent = i + kChatRowsShown >= m->chat.size();
        row.opacity = m->chatShowAll ? 1.0f
                      : recent       ? std::clamp((kChatLifetime - row.age) / 2.0f, 0.0f, 1.0f)
                                     : 0.0f;
    }
    for (auto& track : m->hudTrackers)
        track();
    m->context->Update();
    // The newest friends chat in view (the lines are laid out by now).
    if (m->scrollConversation && friendsOpen()) {
        if (Rml::Element* messages = m->friendsDoc->GetElementById("messages")) {
            messages->SetScrollTop(messages->GetScrollHeight());
            m->scrollConversation = false;
        }
    }
}

void Ui::pushMessage(std::string text, MessageKind kind)
{
    const char* k = kind == MessageKind::Good ? "good" : kind == MessageKind::Bad ? "bad" : "info";
    m->messages.push_back({std::move(text), k});
    if (m->messages.size() > kMaxMessages)
        m->messages.erase(m->messages.begin());
}

void Ui::pushChat(std::string who, std::string whoColor, std::string text, std::string textColor)
{
    // An empty colour isn't valid CSS: RmlUi would complain on every update.
    if (whoColor.empty())
        whoColor = "#ffffff";
    if (textColor.empty())
        textColor = "#e8eef2";
    m->chat.push_back({std::move(who), std::move(whoColor), std::move(text), std::move(textColor)});
    if (m->chat.size() > kMaxChatRows)
        m->chat.erase(m->chat.begin());
}

void Ui::openChat(std::string prefill)
{
    if (!m->chatDoc)
        return;
    m->chatDoc->Show();
    if (auto* input = dynamic_cast<Rml::ElementFormControlInput*>(m->chatDoc->GetElementById("line"))) {
        input->SetValue(prefill);
        input->Focus();
        const int end = static_cast<int>(prefill.size());
        input->SetSelectionRange(end, end);
    }
    m->chatShowAll = true;
}

void Ui::closeChat()
{
    if (!m->chatDoc)
        return;
    if (auto* input = dynamic_cast<Rml::ElementFormControlInput*>(m->chatDoc->GetElementById("line"))) {
        input->SetValue("");
        input->Blur();
    }
    m->chatDoc->Hide();
    m->chatShowAll = false;
}

bool Ui::chatOpen() const
{
    return m->chatDoc && m->chatDoc->IsVisible();
}

std::optional<std::string> Ui::takeChatLine()
{
    return std::exchange(m->chatLine, std::nullopt);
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

void Ui::showMainMenu(const MainMenuState& s)
{
    m->menuName = s.name;
    m->menuAddress = s.address;
    m->recent.assign(s.recent.begin(), s.recent.end());
    m->menuMaps.assign(s.maps.begin(), s.maps.end());
    m->offlineMap = s.offlineMap;
    m->offlineMode = s.offlineMode;
    m->menuStatus = s.status;
    m->menuStatusBad = s.statusBad;
    m->menuBusy = s.busy;
    m->menuNoAuth = s.noAuth;
    m->menuModel.DirtyAllVariables();
    m->menuDoc->Show();
}

void Ui::setMainMenuStatus(std::string status, bool bad, bool busy)
{
    m->menuStatus = std::move(status);
    m->menuStatusBad = bad;
    m->menuBusy = busy;
    m->menuModel.DirtyAllVariables();
}

void Ui::setAccount(const AccountState& a)
{
    m->accountEnabled = a.enabled;
    m->accountName = a.name;
    m->accountProviders.assign(a.providers.begin(), a.providers.end());
    m->accountNote = a.note;
    m->accountNoteBad = a.noteBad;
    m->accountWaiting = a.waiting;
    m->menuServers.clear();
    for (std::size_t i = 0; i < a.servers.size(); ++i)
        m->menuServers.push_back({static_cast<int>(i), a.servers[i].name, a.servers[i].detail, a.servers[i].official});
    m->serversNote = a.serversNote;
    m->menuModel.DirtyAllVariables();
}

void Ui::hideMainMenu()
{
    m->menuDoc->Hide();
}

bool Ui::mainMenuOpen() const
{
    return m->menuDoc && m->menuDoc->IsVisible();
}

void Ui::showGameMenu(std::string where, bool online, bool inLobby)
{
    m->where = std::move(where);
    m->online = online;
    m->inLobby = inLobby;
    m->gameMenuModel.DirtyAllVariables();
    m->gameMenuDoc->Show(Rml::ModalFlag::Modal);
}

void Ui::hideGameMenu()
{
    m->gameMenuDoc->Hide();
}

bool Ui::gameMenuOpen() const
{
    return m->gameMenuDoc && m->gameMenuDoc->IsVisible();
}

void Ui::showRooms()
{
    m->creating = false;
    m->roomProblem.clear();
    m->roomsModel.DirtyAllVariables();
    m->roomsDoc->Show(Rml::ModalFlag::Modal);
}

void Ui::hideRooms()
{
    m->roomsDoc->Hide();
}

bool Ui::roomsOpen() const
{
    return m->roomsDoc && m->roomsDoc->IsVisible();
}

void Ui::setRooms(const RoomBrowserState& s)
{
    m->server = s.server;
    m->roomsInLobby = s.inLobby;
    m->rooms.clear();
    for (const RoomRow& r : s.rooms)
        m->rooms.push_back({static_cast<int>(r.id), r.name, r.detail, r.players, r.mine, r.permanent, r.full});
    m->canCreate = s.canCreate;
    m->roomMaps.assign(s.maps.begin(), s.maps.end());
    m->roomModes.clear();
    for (const RoomModeChoice& mode : s.modes)
        m->roomModes.push_back({std::to_string(mode.id), mode.name});
    // Keep the scripts already picked.
    std::vector<ScriptRowModel> scripts;
    for (const std::string& id : s.scripts) {
        bool selected = false;
        for (const ScriptRowModel& old : m->roomScripts)
            selected = selected || (old.id == id && old.selected);
        const auto slash = id.find_last_of('/');
        scripts.push_back({id, slash == std::string::npos ? id : id.substr(slash + 1), selected});
    }
    m->roomScripts = std::move(scripts);
    m->maxBots = s.maxBots;
    m->suggestedName = s.suggestedName;
    if (!s.canCreate)
        m->creating = false;
    m->roomsModel.DirtyAllVariables();
}

void Ui::setRoomProblem(std::string problem)
{
    m->roomProblem = std::move(problem);
    m->roomsModel.DirtyVariable("problem");
}

void Ui::showFriends()
{
    m->scrollConversation = true;
    m->friendsModel.DirtyAllVariables();
    m->friendsDoc->Show(Rml::ModalFlag::Modal);
}

void Ui::hideFriends()
{
    m->friendsDoc->Hide();
}

bool Ui::friendsOpen() const
{
    return m->friendsDoc && m->friendsDoc->IsVisible();
}

void Ui::setFriends(const FriendsState& s)
{
    m->friendsConnected = s.connected;
    m->appearOffline = s.appearOffline;
    m->friendRows.clear();
    for (const FriendRow& f : s.friends)
        m->friendRows.push_back({f.id, f.name, f.status, f.online, f.unread});
    const auto people = [](const std::vector<PersonRow>& from, std::vector<PersonRowModel>& to) {
        to.clear();
        for (const PersonRow& p : from)
            to.push_back({p.id, p.name});
    };
    people(s.incoming, m->incomingRows);
    people(s.outgoing, m->outgoingRows);
    people(s.blocked, m->blockedRows);
    if (s.selected != m->selectedFriend || s.conversation.size() != m->conversation.size())
        m->scrollConversation = true;
    m->selectedFriend = s.selected;
    m->selectedName = s.selectedName;
    m->selectedStatus = s.selectedStatus;
    m->conversation.clear();
    for (const FriendChatRow& l : s.conversation)
        m->conversation.push_back({l.who, l.text, l.mine, l.system});
    m->friendsNote = s.note;
    m->friendsNoteBad = s.noteBad;
    // add_name and say are what the player is typing: left alone.
    m->friendsModel.DirtyVariable("connected");
    m->friendsModel.DirtyVariable("appear_offline");
    m->friendsModel.DirtyVariable("friends");
    m->friendsModel.DirtyVariable("incoming");
    m->friendsModel.DirtyVariable("outgoing");
    m->friendsModel.DirtyVariable("blocked");
    m->friendsModel.DirtyVariable("selected");
    m->friendsModel.DirtyVariable("selected_name");
    m->friendsModel.DirtyVariable("selected_status");
    m->friendsModel.DirtyVariable("conversation");
    m->friendsModel.DirtyVariable("note");
    m->friendsModel.DirtyVariable("note_bad");
}

const char* rankTierName(int tier)
{
    static constexpr const char* kNames[] = {"Unranked", "Bronze", "Silver", "Gold", "Platinum", "Diamond"};
    return kNames[std::clamp(tier, 0, 5)];
}

glm::vec3 rankTierColor(int tier)
{
    static constexpr glm::vec3 kColors[] = {{0.55f, 0.6f, 0.64f}, {0.79f, 0.54f, 0.32f}, {0.76f, 0.8f, 0.83f},
                                            {0.94f, 0.78f, 0.29f}, {0.44f, 0.84f, 0.79f}, {0.56f, 0.72f, 1.0f}};
    return kColors[std::clamp(tier, 0, 5)];
}

void Ui::showStats()
{
    m->statsModel.DirtyAllVariables();
    m->statsDoc->Show(Rml::ModalFlag::Modal);
}

void Ui::hideStats()
{
    m->statsDoc->Hide();
}

bool Ui::statsOpen() const
{
    return m->statsDoc && m->statsDoc->IsVisible();
}

void Ui::setStats(const StatsState& s)
{
    m->statsLoading = s.loading;
    m->seasons.assign(s.seasons.begin(), s.seasons.end());
    m->season = s.season;
    m->seasonInfo = s.seasonInfo;
    m->hasMine = s.hasMine;
    m->tierName = rankTierName(s.tier);
    m->tierColor = cssColor(rankTierColor(s.tier));
    m->headline = s.headline;
    m->placement = s.placement;
    m->mine.clear();
    for (const StatsLine& l : s.mine)
        m->mine.push_back({l.label, l.value});
    m->leaders.clear();
    for (const StatsLeaderRow& r : s.leaders)
        m->leaders.push_back({std::to_string(r.place), r.name, rankTierName(r.tier), cssColor(rankTierColor(r.tier)), r.rating,
                              r.matches, r.wins, r.mine});
    m->statsNote = s.note;
    m->statsNoteBad = s.noteBad;
    m->statsModel.DirtyAllVariables();
}

void Ui::setStatsAvailable(bool available)
{
    m->statsAvailable = available;
    m->gameMenuModel.DirtyVariable("stats_available");
    m->menuModel.DirtyVariable("stats_available");
}

void Ui::setGraphicsQuality(std::string label)
{
    m->graphics = std::move(label);
    m->gameMenuModel.DirtyVariable("graphics");
}

void Ui::setEffectSwitches(bool bloom, bool fxaa, bool ssao, bool lights, bool decals)
{
    m->fxBloom = bloom;
    m->fxFxaa = fxaa;
    m->fxSsao = ssao;
    m->fxLights = lights;
    m->fxDecals = decals;
    for (const char* name : {"fx_bloom", "fx_fxaa", "fx_ssao", "fx_lights", "fx_decals"})
        m->gameMenuModel.DirtyVariable(name);
}

void Ui::setVolumes(int master, int effects, int engines, int ui)
{
    m->volMaster = master;
    m->volEffects = effects;
    m->volEngines = engines;
    m->volInterface = ui;
    for (const char* name : {"vol_master", "vol_effects", "vol_engines", "vol_interface"})
        m->gameMenuModel.DirtyVariable(name);
}

void Ui::setFriendsAvailable(bool available)
{
    m->friendsAvailable = available;
    m->gameMenuModel.DirtyVariable("friends_available");
}

bool Ui::overlayOpen() const
{
    return loadoutOpen() || mainMenuOpen() || gameMenuOpen() || roomsOpen() || chatOpen() || friendsOpen() ||
           statsOpen();
}

std::vector<UiAction> Ui::takeActions()
{
    return std::exchange(m->actions, {});
}

} // namespace tg::ui
