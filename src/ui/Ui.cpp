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

namespace tg::ui
{

namespace
{

// Rows bound into the documents (plain strings so RCSS can use them directly).
struct OptionRow
{
    Rml::String id;
    Rml::String name;
    Rml::String detail;
    bool selected = false;
    bool operator==(const OptionRow&) const = default;
};
struct WeaponRow
{
    Rml::String name;
    Rml::String color;       // rgb(...) for the bar fill
    Rml::String fill = "0%"; // width, e.g. "42%"
    Rml::String ammo;        // round count, or "" for unlimited
    Rml::String ammoFill = "0%";
    bool hasAmmo = false;
    bool usable = true;
    bool held = false;
    bool operator==(const WeaponRow&) const = default;
};
struct HelpRowModel
{
    Rml::String keys, what;
    bool done = false;
    bool operator==(const HelpRowModel&) const = default;
};
struct PerfRowModel
{
    Rml::String name;
    Rml::String average, worst; // "1.23"
    Rml::String fill = "0%";    // the average against the frame budget
    bool gpu = false;
    bool over = false; // the worst frame overran the budget
    bool operator==(const PerfRowModel&) const = default;
};
struct TeamRow
{
    Rml::String name;
    Rml::String color;
    int score = 0;
    bool mine = false;
    Rml::String flag;
    bool operator==(const TeamRow&) const = default;
};
struct ScoreRow
{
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
struct StatsLineModel
{
    Rml::String label, value;
};
struct LeaderRowModel
{
    Rml::String place; // as text: RmlUi variants don't hold 64-bit integers everywhere
    Rml::String name, tier, tierColor;
    int rating = 0, matches = 0, wins = 0;
    bool mine = false;
};
struct FriendRowModel
{
    std::int64_t id = 0;
    Rml::String name, status;
    bool online = false;
    int unread = 0;
};
struct PersonRowModel
{
    std::int64_t id = 0;
    Rml::String name;
};
struct FriendLineModel
{
    Rml::String who, text;
    bool mine = false, system = false;
};
struct ServerRowModel
{
    int index = 0;
    Rml::String name, detail;
    bool official = false;
};
struct RoomRowModel
{
    int id = 0;
    Rml::String name, detail, players;
    bool mine = false, permanent = true, full = false;
};
struct ModeRowModel
{
    Rml::String id, name;
};
struct ScriptRowModel
{
    Rml::String id, name;
    bool selected = false;
};
struct KeyRowModel
{
    Rml::String name, key1, key2;
    int first = 0, second = 0; // the slots' numbers: action * KEYS_PER_ACTION + slot
};
struct ChatRow
{
    Rml::String who, whoColor, text, textColor;
    float age = 0.0f;
    float opacity = 1.0f;
    bool operator==(const ChatRow&) const = default;
};
struct MessageRow
{
    Rml::String text;
    Rml::String kind; // info, good, bad
    float age = 0.0f;
    float opacity = 1.0f;
    bool operator==(const MessageRow&) const = default;
};

// The SDL system interface, with RmlUi's log sent to ours.
class SystemInterface final : public SystemInterface_SDL
{
public:
    using SystemInterface_SDL::SystemInterface_SDL;
    bool LogMessage(Rml::Log::Type type, const Rml::String& message) override
    {
        switch (type)
        {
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

constexpr float MESSAGE_LIFETIME = 6.0f;
constexpr std::size_t MAX_MESSAGES = 6;
constexpr float CHAT_LIFETIME = 12.0f;
constexpr std::size_t MAX_CHAT_ROWS = 12;  // shown while the chat line is open
constexpr std::size_t CHAT_ROWS_SHOWN = 6; // otherwise, the newest ones, fading
constexpr float REFERENCE_HEIGHT = 720.0f; // 1 dp = 1 px at this height

std::vector<OptionRow> ToRows(const std::vector<game::LoadoutOption>& options)
{
    std::vector<OptionRow> rows;
    rows.reserve(options.size());
    for (const auto& o : options)
    {
        rows.push_back({o.id, o.name, o.detail, o.selected});
    }
    return rows;
}

Rml::String Percent(float fraction)
{
    return std::format("{:.1f}%", std::clamp(fraction, 0.0f, 1.0f) * 100.0f);
}

Rml::String CssColor(const glm::vec3& c)
{
    auto byte = [](float v)
    {
        return static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 255.0f);
    };
    return std::format("rgb({}, {}, {})", byte(c.r), byte(c.g), byte(c.b));
}

} // namespace

struct Ui::Impl
{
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
    Rml::String botMap, botMode, botSkill, botCount;
    std::vector<Rml::String> recent, menuMaps;
    bool menuStatusBad = false, menuBusy = false, menuNoAuth = false;
    Rml::String playMode = "online"; // the section shown: online, bots or solo; kept until the game quits
    bool quickplay = false;
    Rml::String quickplayNote;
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

    void SendFriendChat()
    {
        if (selectedFriend == 0 || say.empty())
        {
            return;
        }
        UiAction a;
        a.kind = UiAction::Kind::FRIEND_SEND;
        a.accountId = selectedFriend;
        a.text = say;
        actions.push_back(std::move(a));
        say.clear();
        friendsModel.DirtyVariable("say");
    }

    void AddFriend()
    {
        if (addName.empty())
        {
            return;
        }
        UiAction a;
        a.kind = UiAction::Kind::FRIEND_ADD;
        a.name = addName;
        actions.push_back(std::move(a));
        addName.clear();
        friendsModel.DirtyVariable("add_name");
    }

    bool BindFriends()
    {
        Rml::DataModelConstructor c = context->CreateDataModel("friends");
        if (!c)
        {
            return false;
        }
        if (auto s = c.RegisterStruct<FriendRowModel>())
        {
            s.RegisterMember("id", &FriendRowModel::id);
            s.RegisterMember("name", &FriendRowModel::name);
            s.RegisterMember("status", &FriendRowModel::status);
            s.RegisterMember("online", &FriendRowModel::online);
            s.RegisterMember("unread", &FriendRowModel::unread);
        }
        c.RegisterArray<std::vector<FriendRowModel>>();
        if (auto s = c.RegisterStruct<PersonRowModel>())
        {
            s.RegisterMember("id", &PersonRowModel::id);
            s.RegisterMember("name", &PersonRowModel::name);
        }
        c.RegisterArray<std::vector<PersonRowModel>>();
        if (auto s = c.RegisterStruct<FriendLineModel>())
        {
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
        const auto withId = [this](UiAction::Kind kind)
        {
            return [this, kind](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args)
            {
                if (args.empty())
                {
                    return;
                }
                UiAction a;
                a.kind = kind;
                a.accountId = args[0].Get<std::int64_t>();
                if (a.accountId != 0)
                {
                    actions.push_back(std::move(a));
                }
            };
        };
        c.BindEventCallback("accept", withId(UiAction::Kind::FRIEND_ACCEPT));
        c.BindEventCallback("decline", withId(UiAction::Kind::FRIEND_DECLINE));
        c.BindEventCallback("select", withId(UiAction::Kind::FRIEND_SELECT));
        c.BindEventCallback("unfriend", withId(UiAction::Kind::FRIEND_REMOVE));
        c.BindEventCallback("block", withId(UiAction::Kind::FRIEND_BLOCK));
        c.BindEventCallback("unblock", withId(UiAction::Kind::FRIEND_UNBLOCK));
        c.BindEventCallback("add",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                AddFriend();
                            });
        c.BindEventCallback("add_on_enter",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args)
                            {
                                if (!args.empty() && args[0].Get<bool>())
                                {
                                    AddFriend();
                                }
                            });
        c.BindEventCallback("send",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                SendFriendChat();
                            });
        c.BindEventCallback("send_on_enter",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args)
                            {
                                if (!args.empty() && args[0].Get<bool>())
                                {
                                    SendFriendChat();
                                }
                            });
        c.BindEventCallback("toggle_offline",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                UiAction a;
                                a.kind = UiAction::Kind::FRIEND_APPEAR_OFFLINE;
                                a.flag = appearOffline;
                                actions.push_back(std::move(a));
                            });
        c.BindEventCallback("close",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                friendsDoc->Hide();
                                Act(UiAction::Kind::FRIENDS_CLOSED);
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
    int volMaster = 80, volEffects = 100, volEngines = 100, volInterface = 100;          // and volumes (%)
    std::vector<Rml::String> seasons;
    Rml::String season, seasonInfo, tierName, tierColor, headline, placement, statsNote;
    std::vector<StatsLineModel> mine;
    std::vector<LeaderRowModel> leaders;

    bool BindStats()
    {
        Rml::DataModelConstructor c = context->CreateDataModel("stats");
        if (!c)
        {
            return false;
        }
        if (auto s = c.RegisterStruct<StatsLineModel>())
        {
            s.RegisterMember("label", &StatsLineModel::label);
            s.RegisterMember("value", &StatsLineModel::value);
        }
        c.RegisterArray<std::vector<StatsLineModel>>();
        if (auto s = c.RegisterStruct<LeaderRowModel>())
        {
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
        c.BindEventCallback("pick_season",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args)
                            {
                                if (args.empty())
                                {
                                    return;
                                }
                                UiAction a;
                                a.kind = UiAction::Kind::STATS_SEASON;
                                a.text = args[0].Get<Rml::String>();
                                actions.push_back(std::move(a));
                            });
        c.BindEventCallback("close",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                statsDoc->Hide();
                                Act(UiAction::Kind::STATS_CLOSED);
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
    Rml::String notice, noticeDetail, hint;
    bool perfVisible = false;
    Rml::String perfSummary;
    std::vector<Rml::String> perfNotes;
    std::vector<PerfRowModel> perfRows;
    std::vector<HelpRowModel> helpRows;
    bool helpVisible = false;
    Rml::String helpNote;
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

    void RefreshLoadout()
    {
        chassis = ToRows(editor->ChassisOptions());
        mains = ToRows(editor->MainOptions());
        alts = ToRows(editor->AltOptions());
        passives = ToRows(editor->PassiveOptions());
        actives = ToRows(editor->ActiveOptions());
        presets = ToRows(editor->PresetOptions());
        slots = editor->SlotSummary();
        problem = editor->GetProblem();
        loadoutModel.DirtyAllVariables();
    }

    void Resize()
    {
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window, &w, &h);
        context->SetDimensions({w, h});
        context->SetDensityIndependentPixelRatio(std::max(1.0f, static_cast<float>(h) / REFERENCE_HEIGHT));
    }

    // HUD variables are compared with what was last shown each frame, and
    // only those that changed are marked dirty: re-evaluating every binding
    // (both score lists, the weapons...) each frame cost over a millisecond.
    std::vector<std::function<void()>> hudTrackers;
    template <class T>
    void BindHudVar(Rml::DataModelConstructor& c, const char* name, T* value)
    {
        c.Bind(name, value);
        hudTrackers.push_back(
            [this, name, value, last = std::optional<T>()]() mutable
            {
                if (last && *last == *value)
                {
                    return;
                }
                last = *value;
                hudModel.DirtyVariable(name);
            });
    }

    bool BindHud()
    {
        Rml::DataModelConstructor c = context->CreateDataModel("hud");
        if (!c)
        {
            return false;
        }
        if (auto s = c.RegisterStruct<WeaponRow>())
        {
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
        if (auto s = c.RegisterStruct<MessageRow>())
        {
            s.RegisterMember("text", &MessageRow::text);
            s.RegisterMember("kind", &MessageRow::kind);
            s.RegisterMember("opacity", &MessageRow::opacity);
        }
        c.RegisterArray<std::vector<MessageRow>>();
        if (auto s = c.RegisterStruct<TeamRow>())
        {
            s.RegisterMember("name", &TeamRow::name);
            s.RegisterMember("color", &TeamRow::color);
            s.RegisterMember("score", &TeamRow::score);
            s.RegisterMember("mine", &TeamRow::mine);
            s.RegisterMember("flag", &TeamRow::flag);
        }
        c.RegisterArray<std::vector<TeamRow>>();
        if (auto s = c.RegisterStruct<ScoreRow>())
        {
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
        BindHudVar(c, "mode_name", &modeName);
        BindHudVar(c, "goal", &goal);
        BindHudVar(c, "clock", &clock);
        BindHudVar(c, "standing", &standing);
        BindHudVar(c, "banner", &banner);
        BindHudVar(c, "banner_sub", &bannerSub);
        BindHudVar(c, "teams", &teams);
        BindHudVar(c, "board", &board);
        BindHudVar(c, "board_visible", &boardVisible);
        BindHudVar(c, "side", &side);
        BindHudVar(c, "side_visible", &sideVisible);
        BindHudVar(c, "show_captures", &showCaptures);
        BindHudVar(c, "show_teams", &showTeams);
        BindHudVar(c, "visible", &hudVisible);
        BindHudVar(c, "hp_text", &hpText);
        BindHudVar(c, "hp_fill", &hpFill);
        BindHudVar(c, "charge_text", &chargeText);
        BindHudVar(c, "charge_fill", &chargeFill);
        BindHudVar(c, "weapons", &weapons);
        BindHudVar(c, "active_name", &activeName);
        BindHudVar(c, "active_state", &activeState);
        BindHudVar(c, "active_on", &activeOn);
        BindHudVar(c, "notice", &notice);
        BindHudVar(c, "notice_detail", &noticeDetail);
        BindHudVar(c, "hint", &hint);
        if (auto s = c.RegisterStruct<PerfRowModel>())
        {
            s.RegisterMember("name", &PerfRowModel::name);
            s.RegisterMember("average", &PerfRowModel::average);
            s.RegisterMember("worst", &PerfRowModel::worst);
            s.RegisterMember("fill", &PerfRowModel::fill);
            s.RegisterMember("gpu", &PerfRowModel::gpu);
            s.RegisterMember("over", &PerfRowModel::over);
        }
        c.RegisterArray<std::vector<PerfRowModel>>();
        c.RegisterArray<std::vector<Rml::String>>(); // the overlay's notes (the first model to need it)
        BindHudVar(c, "perf_visible", &perfVisible);
        BindHudVar(c, "perf_summary", &perfSummary);
        BindHudVar(c, "perf_notes", &perfNotes);
        BindHudVar(c, "perf_rows", &perfRows);
        if (auto s = c.RegisterStruct<HelpRowModel>())
        {
            s.RegisterMember("keys", &HelpRowModel::keys);
            s.RegisterMember("what", &HelpRowModel::what);
            s.RegisterMember("done", &HelpRowModel::done);
        }
        c.RegisterArray<std::vector<HelpRowModel>>();
        BindHudVar(c, "help_rows", &helpRows);
        BindHudVar(c, "help_visible", &helpVisible);
        BindHudVar(c, "help_note", &helpNote);
        BindHudVar(c, "messages", &messages);
        if (auto s = c.RegisterStruct<ChatRow>())
        {
            s.RegisterMember("who", &ChatRow::who);
            s.RegisterMember("who_color", &ChatRow::whoColor);
            s.RegisterMember("text", &ChatRow::text);
            s.RegisterMember("text_color", &ChatRow::textColor);
            s.RegisterMember("opacity", &ChatRow::opacity);
        }
        c.RegisterArray<std::vector<ChatRow>>();
        BindHudVar(c, "chat", &chat);
        BindHudVar(c, "chat_open", &chatShowAll);
        hudModel = c.GetModelHandle();
        return true;
    }

    bool BindLoadout()
    {
        Rml::DataModelConstructor c = context->CreateDataModel("loadout");
        if (!c)
        {
            return false;
        }
        if (auto s = c.RegisterStruct<OptionRow>())
        {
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
        c.BindEventCallback("pick",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args)
                            {
                                if (args.size() < 2 || !editor)
                                {
                                    return;
                                }
                                const Rml::String kind = args[0].Get<Rml::String>();
                                const Rml::String id = args[1].Get<Rml::String>();
                                if (kind == "chassis")
                                {
                                    editor->SetChassis(id);
                                }
                                else if (kind == "main")
                                {
                                    editor->SetMain(id);
                                }
                                else if (kind == "alt")
                                {
                                    editor->SetAlt(id);
                                }
                                else if (kind == "passive")
                                {
                                    editor->TogglePassive(id);
                                }
                                else if (kind == "active")
                                {
                                    editor->SetActive(id);
                                }
                                else if (kind == "preset")
                                {
                                    editor->ApplyPreset(id);
                                }
                                RefreshLoadout();
                            });
        c.BindEventCallback("deploy",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                if (editor && editor->GetProblem().empty())
                                {
                                    choice = editor->GetLoadout();
                                    loadoutDoc->Hide();
                                }
                            });
        c.BindEventCallback("cancel",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                loadoutDoc->Hide();
                            });
        loadoutModel = c.GetModelHandle();
        return true;
    }

    void Act(UiAction::Kind kind)
    {
        UiAction a;
        a.kind = kind;
        actions.push_back(std::move(a));
    }

    void ConnectFromMenu()
    {
        if (menuBusy || menuAddress.empty())
        {
            return;
        }
        UiAction a;
        a.kind = UiAction::Kind::CONNECT;
        a.name = menuName;
        a.address = menuAddress;
        a.noAuth = menuNoAuth;
        actions.push_back(std::move(a));
    }

    bool BindMenu()
    {
        Rml::DataModelConstructor c = context->CreateDataModel("menu");
        if (!c)
        {
            return false;
        }
        c.RegisterArray<std::vector<Rml::String>>();
        if (auto s = c.RegisterStruct<ServerRowModel>())
        {
            s.RegisterMember("index", &ServerRowModel::index);
            s.RegisterMember("name", &ServerRowModel::name);
            s.RegisterMember("detail", &ServerRowModel::detail);
            s.RegisterMember("official", &ServerRowModel::official);
        }
        c.RegisterArray<std::vector<ServerRowModel>>();
        c.Bind("servers", &menuServers);
        c.Bind("servers_note", &serversNote);
        c.Bind("no_auth", &menuNoAuth);
        c.BindEventCallback("join_listed",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args)
                            {
                                if (menuBusy || args.empty())
                                {
                                    return;
                                }
                                UiAction a;
                                a.kind = UiAction::Kind::JOIN_LISTED;
                                a.name = menuName;
                                a.serverIndex = static_cast<std::size_t>(args[0].Get<int>());
                                actions.push_back(std::move(a));
                            });
        c.Bind("play_mode", &playMode);
        c.Bind("quickplay_ready", &quickplay);
        c.Bind("quickplay_note", &quickplayNote);
        c.BindEventCallback("quickplay",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                if (menuBusy || !quickplay)
                                {
                                    return;
                                }
                                UiAction a;
                                a.kind = UiAction::Kind::QUICKPLAY;
                                a.name = menuName;
                                actions.push_back(std::move(a));
                            });
        c.BindEventCallback("refresh_servers",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                Act(UiAction::Kind::REFRESH_SERVERS);
                            });
        c.Bind("name", &menuName);
        c.Bind("address", &menuAddress);
        c.Bind("recent", &recent);
        c.Bind("maps", &menuMaps);
        c.Bind("offline_map", &offlineMap);
        c.Bind("offline_mode", &offlineMode);
        c.Bind("bot_map", &botMap);
        c.Bind("bot_mode", &botMode);
        c.Bind("bot_skill", &botSkill);
        c.Bind("bot_count", &botCount);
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
        c.BindEventCallback("sign_in",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args)
                            {
                                if (args.empty())
                                {
                                    return;
                                }
                                UiAction a;
                                a.kind = UiAction::Kind::SIGN_IN;
                                a.provider = args[0].Get<Rml::String>();
                                actions.push_back(std::move(a));
                            });
        c.BindEventCallback("sign_out",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                Act(UiAction::Kind::SIGN_OUT);
                            });
        c.BindEventCallback("open_friends",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                Act(UiAction::Kind::OPEN_FRIENDS);
                            });
        c.BindEventCallback("open_settings",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                Act(UiAction::Kind::OPEN_SETTINGS);
                            });
        c.BindEventCallback("open_stats",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                Act(UiAction::Kind::OPEN_STATS);
                            });
        c.BindEventCallback("cancel_sign_in",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                Act(UiAction::Kind::CANCEL_SIGN_IN);
                            });
        c.BindEventCallback("connect",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                ConnectFromMenu();
                            });
        c.BindEventCallback("pick_recent",
                            [this](Rml::DataModelHandle h, Rml::Event&, const Rml::VariantList& args)
                            {
                                if (args.empty())
                                {
                                    return;
                                }
                                menuAddress = args[0].Get<Rml::String>();
                                h.DirtyVariable("address");
                                ConnectFromMenu();
                            });
        c.BindEventCallback("play_offline",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                if (menuBusy)
                                {
                                    return;
                                }
                                UiAction a;
                                a.kind = UiAction::Kind::PLAY_OFFLINE;
                                a.name = menuName;
                                a.map = offlineMap;
                                a.mode = offlineMode;
                                actions.push_back(std::move(a));
                            });
        c.BindEventCallback("play_bots",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                if (menuBusy)
                                {
                                    return;
                                }
                                UiAction a;
                                a.kind = UiAction::Kind::PLAY_BOTS;
                                a.name = menuName;
                                a.map = botMap;
                                a.mode = botMode;
                                a.text = botSkill;
                                a.count = std::atoi(botCount.c_str());
                                actions.push_back(std::move(a));
                            });
        c.BindEventCallback("quit",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                Act(UiAction::Kind::QUIT);
                            });
        menuModel = c.GetModelHandle();
        return true;
    }

    // The settings model (graphics, effects and volumes are above).
    Rml::ElementDocument* settingsDoc = nullptr;
    Rml::DataModelHandle settingsModel;
    Rml::String settingsPage = "controls";
    Rml::String sensitivity, fieldOfView, settingsNote, logFile;
    bool invertMouse = false, fullscreen = false, vsync = true, vsyncChoice = true, logFolder = true;
    std::vector<KeyRowModel> keyRows;
    int capturing = -1; // the slot waiting for a key (see KeyRowModel), or -1

    void StopCapture()
    {
        capturing = -1;
        settingsModel.DirtyVariable("capturing");
    }

    // While a slot waits for a key, the next key or button pressed is it.
    // True: the event is used up.
    bool CaptureInput(const SDL_Event& event)
    {
        int input = game::NO_INPUT;
        switch (event.type)
        {
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            StopCapture();
            return false;
        case SDL_EVENT_KEY_DOWN:
            if (event.key.repeat)
            {
                return true;
            }
            if (event.key.scancode == SDL_SCANCODE_ESCAPE)
            {
                StopCapture();
                return true;
            }
            if (event.key.scancode != SDL_SCANCODE_BACKSPACE)
            {
                input = static_cast<int>(event.key.scancode);
                if (!game::IsBindable(input))
                {
                    return true; // a key without a number: keep waiting
                }
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            input = game::MOUSE_INPUT + event.button.button;
            if (!game::IsBindable(input))
            {
                return true;
            }
            break;
        case SDL_EVENT_KEY_UP:
        case SDL_EVENT_TEXT_INPUT:
        case SDL_EVENT_MOUSE_WHEEL:
            return true;
        default:
            return false;
        }
        UiAction a;
        a.kind = UiAction::Kind::BIND_KEY;
        a.control = static_cast<game::ControlAction>(static_cast<std::size_t>(capturing) / game::KEYS_PER_ACTION);
        a.slot = static_cast<std::size_t>(capturing) % game::KEYS_PER_ACTION;
        a.input = input;
        actions.push_back(std::move(a));
        StopCapture();
        return true;
    }

    bool BindSettings()
    {
        Rml::DataModelConstructor c = context->CreateDataModel("settings");
        if (!c)
        {
            return false;
        }
        if (auto s = c.RegisterStruct<KeyRowModel>())
        {
            s.RegisterMember("name", &KeyRowModel::name);
            s.RegisterMember("key1", &KeyRowModel::key1);
            s.RegisterMember("key2", &KeyRowModel::key2);
            s.RegisterMember("first", &KeyRowModel::first);
            s.RegisterMember("second", &KeyRowModel::second);
        }
        c.RegisterArray<std::vector<KeyRowModel>>();
        c.Bind("page", &settingsPage);
        c.Bind("sensitivity", &sensitivity);
        c.Bind("invert_y", &invertMouse);
        c.Bind("keys", &keyRows);
        c.Bind("capturing", &capturing);
        c.Bind("note", &settingsNote);
        c.Bind("log_file", &logFile);
        c.Bind("log_folder", &logFolder);
        c.Bind("fullscreen", &fullscreen);
        c.Bind("vsync", &vsync);
        c.Bind("vsync_choice", &vsyncChoice);
        c.Bind("fov", &fieldOfView);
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
        c.BindEventCallback("show",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args)
                            {
                                if (!args.empty())
                                {
                                    settingsPage = args[0].Get<Rml::String>();
                                    settingsNote.clear();
                                    capturing = -1;
                                    settingsModel.DirtyAllVariables();
                                }
                            });
        c.BindEventCallback("capture",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args)
                            {
                                if (!args.empty())
                                {
                                    capturing = args[0].Get<int>();
                                    settingsModel.DirtyVariable("capturing");
                                }
                            });
        // Buttons that name what they change.
        const auto change = [&](const char* event, UiAction::Kind kind, bool up)
        {
            c.BindEventCallback(event,
                                [this, kind, up](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args)
                                {
                                    UiAction a;
                                    a.kind = kind;
                                    a.text = args.empty() ? Rml::String() : args[0].Get<Rml::String>();
                                    a.flag = up;
                                    actions.push_back(std::move(a));
                                });
        };
        change("more", UiAction::Kind::ADJUST_SETTING, true);
        change("less", UiAction::Kind::ADJUST_SETTING, false);
        change("louder", UiAction::Kind::ADJUST_VOLUME, true);
        change("quieter", UiAction::Kind::ADJUST_VOLUME, false);
        change("effect", UiAction::Kind::TOGGLE_EFFECT, true);
        change("graphics", UiAction::Kind::CYCLE_GRAPHICS, true);
        change("logs", UiAction::Kind::OPEN_LOGS, true);
        change("reset", UiAction::Kind::RESET_CONTROLS, true);
        c.BindEventCallback("close",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                settingsDoc->Hide();
                                Act(UiAction::Kind::SETTINGS_CLOSED);
                            });
        settingsModel = c.GetModelHandle();
        return true;
    }

    bool BindGameMenu()
    {
        Rml::DataModelConstructor c = context->CreateDataModel("gamemenu");
        if (!c)
        {
            return false;
        }
        c.Bind("where", &where);
        c.Bind("online", &online);
        c.Bind("in_lobby", &inLobby);
        c.Bind("friends_available", &friendsAvailable);
        c.Bind("stats_available", &statsAvailable);
        c.BindEventCallback("act",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args)
                            {
                                if (args.empty())
                                {
                                    return;
                                }
                                const Rml::String what = args[0].Get<Rml::String>();
                                gameMenuDoc->Hide();
                                if (what == "resume")
                                {
                                    Act(UiAction::Kind::RESUME);
                                }
                                else if (what == "rooms")
                                {
                                    Act(UiAction::Kind::OPEN_ROOMS);
                                }
                                else if (what == "friends")
                                {
                                    Act(UiAction::Kind::OPEN_FRIENDS);
                                }
                                else if (what == "stats")
                                {
                                    Act(UiAction::Kind::OPEN_STATS);
                                }
                                else if (what == "settings")
                                {
                                    Act(UiAction::Kind::OPEN_SETTINGS);
                                }
                                else if (what == "loadout")
                                {
                                    Act(UiAction::Kind::OPEN_LOADOUT);
                                }
                                else if (what == "leave")
                                {
                                    Act(UiAction::Kind::LEAVE_ROOM);
                                }
                                else if (what == "main_menu")
                                {
                                    Act(UiAction::Kind::MAIN_MENU);
                                }
                                else if (what == "quit")
                                {
                                    Act(UiAction::Kind::QUIT);
                                }
                            });
        gameMenuModel = c.GetModelHandle();
        return true;
    }

    void StartCreate()
    {
        creating = true;
        roomProblem.clear();
        if (fName.empty())
        {
            fName = suggestedName;
        }
        if (std::find(roomMaps.begin(), roomMaps.end(), fMap) == roomMaps.end())
        {
            fMap = roomMaps.empty() ? Rml::String() : roomMaps.front();
        }
        if (std::none_of(roomModes.begin(), roomModes.end(),
                         [&](const ModeRowModel& m)
                         {
                             return m.id == fMode;
                         }))
        {
            fMode = roomModes.empty() ? Rml::String() : roomModes.front().id;
        }
        roomsModel.DirtyAllVariables();
    }

    bool BindRooms()
    {
        Rml::DataModelConstructor c = context->CreateDataModel("rooms");
        if (!c)
        {
            return false;
        }
        // std::vector<Rml::String> is registered by BindMenu (types are shared by the context's models).
        if (auto s = c.RegisterStruct<RoomRowModel>())
        {
            s.RegisterMember("id", &RoomRowModel::id);
            s.RegisterMember("name", &RoomRowModel::name);
            s.RegisterMember("detail", &RoomRowModel::detail);
            s.RegisterMember("players", &RoomRowModel::players);
            s.RegisterMember("mine", &RoomRowModel::mine);
            s.RegisterMember("permanent", &RoomRowModel::permanent);
            s.RegisterMember("full", &RoomRowModel::full);
        }
        c.RegisterArray<std::vector<RoomRowModel>>();
        if (auto s = c.RegisterStruct<ModeRowModel>())
        {
            s.RegisterMember("id", &ModeRowModel::id);
            s.RegisterMember("name", &ModeRowModel::name);
        }
        c.RegisterArray<std::vector<ModeRowModel>>();
        if (auto s = c.RegisterStruct<ScriptRowModel>())
        {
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
        c.BindEventCallback("join",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args)
                            {
                                if (args.empty())
                                {
                                    return;
                                }
                                UiAction a;
                                a.kind = UiAction::Kind::JOIN_ROOM;
                                a.roomId = static_cast<std::uint32_t>(args[0].Get<int>());
                                actions.push_back(std::move(a));
                            });
        c.BindEventCallback("leave",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                Act(UiAction::Kind::LEAVE_ROOM);
                            });
        c.BindEventCallback("close",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                roomsDoc->Hide();
                                Act(UiAction::Kind::ROOMS_CLOSED);
                            });
        c.BindEventCallback("start_create",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                StartCreate();
                            });
        c.BindEventCallback("cancel_create",
                            [this](Rml::DataModelHandle h, Rml::Event&, const Rml::VariantList&)
                            {
                                creating = false;
                                roomProblem.clear();
                                h.DirtyAllVariables();
                            });
        c.BindEventCallback("toggle_script",
                            [this](Rml::DataModelHandle h, Rml::Event&, const Rml::VariantList& args)
                            {
                                if (args.empty())
                                {
                                    return;
                                }
                                const Rml::String id = args[0].Get<Rml::String>();
                                for (ScriptRowModel& s : roomScripts)
                                {
                                    if (s.id == id)
                                    {
                                        s.selected = !s.selected;
                                    }
                                }
                                h.DirtyVariable("scripts");
                            });
        c.BindEventCallback("create",
                            [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
                            {
                                UiAction a;
                                a.kind = UiAction::Kind::CREATE_ROOM;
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
                                {
                                    if (s.selected)
                                    {
                                        f.scripts.push_back(s.id);
                                    }
                                }
                                actions.push_back(std::move(a));
                            });
        roomsModel = c.GetModelHandle();
        return true;
    }
};

Ui::Ui() : m_impl(std::make_unique<Impl>())
{
}
Ui::~Ui()
{
    Shutdown();
}

bool Ui::Init(render::Renderer& renderer, const std::filesystem::path& dataDir, const sim::Defs& defs,
              std::string* error)
{
    m_impl->renderer = &renderer;
    m_impl->window = renderer.Window();
    m_impl->defs = &defs;
    m_impl->system = std::make_unique<SystemInterface>(m_impl->window);
    m_impl->render = std::make_unique<RenderInterface_SDL_GPU>(renderer.Device(), m_impl->window);
    Rml::SetSystemInterface(m_impl->system.get());
    Rml::SetRenderInterface(m_impl->render.get());
    if (!Rml::Initialise())
    {
        *error = "RmlUi failed to initialise";
        return false;
    }
    m_impl->initialised = true;

    const std::filesystem::path uiDir = dataDir / "ui";
    for (const char* font : {"LatoLatin-Regular.ttf", "LatoLatin-Bold.ttf"})
    {
        if (!Rml::LoadFontFace((uiDir / "fonts" / font).generic_string()))
        {
            *error = std::string("cannot load font ") + font;
            return false;
        }
    }

    m_impl->context = Rml::CreateContext("main", {1280, 720});
    if (!m_impl->context || !m_impl->BindHud() || !m_impl->BindLoadout() || !m_impl->BindMenu() ||
        !m_impl->BindGameMenu() || !m_impl->BindRooms() || !m_impl->BindFriends() || !m_impl->BindStats() ||
        !m_impl->BindSettings())
    {
        *error = "cannot create the UI context";
        return false;
    }
    m_impl->Resize();
    m_impl->hudDoc = m_impl->context->LoadDocument((uiDir / "hud.rml").generic_string());
    m_impl->loadoutDoc = m_impl->context->LoadDocument((uiDir / "loadout.rml").generic_string());
    m_impl->menuDoc = m_impl->context->LoadDocument((uiDir / "menu.rml").generic_string());
    m_impl->gameMenuDoc = m_impl->context->LoadDocument((uiDir / "gamemenu.rml").generic_string());
    m_impl->roomsDoc = m_impl->context->LoadDocument((uiDir / "rooms.rml").generic_string());
    m_impl->chatDoc = m_impl->context->LoadDocument((uiDir / "chat.rml").generic_string());
    m_impl->friendsDoc = m_impl->context->LoadDocument((uiDir / "friends.rml").generic_string());
    m_impl->statsDoc = m_impl->context->LoadDocument((uiDir / "stats.rml").generic_string());
    m_impl->settingsDoc = m_impl->context->LoadDocument((uiDir / "settings.rml").generic_string());
    if (!m_impl->hudDoc || !m_impl->loadoutDoc || !m_impl->menuDoc || !m_impl->gameMenuDoc || !m_impl->roomsDoc ||
        !m_impl->chatDoc || !m_impl->friendsDoc || !m_impl->statsDoc || !m_impl->settingsDoc)
    {
        *error = "cannot load the documents in data/ui/";
        return false;
    }
    m_impl->hudDoc->Show();

    renderer.SetUiLayer(
        [this](SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, std::uint32_t w, std::uint32_t h)
        {
            m_impl->render->BeginFrame(cmd, target, w, h);
            m_impl->context->Render();
            m_impl->render->EndFrame();
        });
    return true;
}

void Ui::Shutdown()
{
    if (!m_impl->initialised)
    {
        return;
    }
    if (m_impl->renderer)
    {
        m_impl->renderer->SetUiLayer({});
    }
    Rml::Shutdown();
    m_impl->render->Shutdown();
    m_impl->render.reset();
    m_impl->system.reset();
    m_impl->context = nullptr;
    m_impl->initialised = false;
}

bool Ui::HandleEvent(SDL_Event& event)
{
    if (!m_impl->context)
    {
        return false;
    }
    if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED)
    {
        m_impl->Resize();
    }
    // While the HUD is all that's shown, the game keeps the mouse and keys.
    if (!OverlayOpen())
    {
        return false;
    }
    if (m_impl->capturing >= 0 && m_impl->CaptureInput(event))
    {
        return true;
    }
    if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat)
    {
        // Esc closes the top screen: the loadout, the create form, the room
        // browser, the in-game menu (the main menu stays).
        if (ChatOpen() && (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER))
        {
            if (auto* input = dynamic_cast<Rml::ElementFormControlInput*>(m_impl->chatDoc->GetElementById("line")))
            {
                m_impl->chatLine = input->GetValue();
            }
            CloseChat();
            return true;
        }
        if (event.key.key == SDLK_ESCAPE)
        {
            if (ChatOpen())
            {
                CloseChat();
            }
            else if (LoadoutOpen())
            {
                CloseLoadout();
            }
            else if (SettingsOpen())
            {
                HideSettings();
                m_impl->Act(UiAction::Kind::SETTINGS_CLOSED);
            }
            else if (StatsOpen())
            {
                HideStats();
                m_impl->Act(UiAction::Kind::STATS_CLOSED);
            }
            else if (FriendsOpen())
            {
                HideFriends();
                m_impl->Act(UiAction::Kind::FRIENDS_CLOSED);
            }
            else if (RoomsOpen() && m_impl->creating)
            {
                m_impl->creating = false;
                m_impl->roomProblem.clear();
                m_impl->roomsModel.DirtyAllVariables();
            }
            else if (RoomsOpen())
            {
                HideRooms();
                m_impl->Act(UiAction::Kind::ROOMS_CLOSED);
            }
            else if (GameMenuOpen())
            {
                HideGameMenu();
                m_impl->Act(UiAction::Kind::RESUME);
            }
            return true;
        }
        if ((event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER) && MainMenuOpen() && !LoadoutOpen() &&
            !FriendsOpen() && !StatsOpen() && !SettingsOpen())
        {
            RmlSDL::InputEventHandler(m_impl->context, m_impl->window, event); // the field's last edit first
            const Rml::Element* focus = m_impl->context->GetFocusElement();
            if (m_impl->playMode == "online" && focus && focus->GetId() == "address")
            {
                m_impl->ConnectFromMenu();
            }
            return true;
        }
    }
    RmlSDL::InputEventHandler(m_impl->context, m_impl->window, event);
    switch (event.type)
    {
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

void Ui::Update(float dt, const HudState& hud)
{
    if (!m_impl->context)
    {
        return;
    }
    m_impl->hudVisible = hud.visible;
    m_impl->hpText = std::format("{:.0f}", std::max(0.0f, hud.hitPoints));
    m_impl->hpFill = Percent(hud.hitPoints / hud.maxHitPoints);
    m_impl->chargeText = std::format("{:.0f}", hud.charge);
    m_impl->chargeFill = Percent(hud.charge / hud.capacitor);
    m_impl->weapons.clear();
    for (const HudWeapon& w : hud.weapons)
    {
        WeaponRow row;
        row.name = w.name;
        row.color = CssColor(w.held ? glm::vec3(0.5f, 0.8f, 1.0f) : w.color);
        row.fill = Percent(w.ready);
        row.hasAmmo = w.ammo >= 0;
        if (row.hasAmmo)
        {
            row.ammo = std::format("{}", w.ammo);
            row.ammoFill = Percent(w.maxAmmo > 0 ? static_cast<float>(w.ammo) / static_cast<float>(w.maxAmmo) : 0.0f);
        }
        row.usable = w.usable;
        row.held = w.held;
        m_impl->weapons.push_back(std::move(row));
    }
    m_impl->activeName = hud.activeName;
    m_impl->activeState = hud.activeState;
    m_impl->activeOn = hud.activeOn;
    m_impl->notice = hud.notice;
    m_impl->noticeDetail = hud.noticeDetail;
    m_impl->hint = hud.hint;
    m_impl->perfVisible = hud.perf.visible;
    m_impl->perfSummary = hud.perf.summary;
    m_impl->perfNotes.assign(hud.perf.notes.begin(), hud.perf.notes.end());
    m_impl->perfRows.clear();
    for (const HudPerfRow& r : hud.perf.rows)
    {
        m_impl->perfRows.push_back({r.name, std::format("{:.2f}", r.averageMs), std::format("{:.2f}", r.worstMs),
                                    Percent(static_cast<float>(r.averageMs / hud.perf.budgetMs)), r.gpu,
                                    r.worstMs > hud.perf.budgetMs});
    }

    m_impl->helpVisible = !hud.help.rows.empty();
    m_impl->helpNote = hud.help.note;
    m_impl->helpRows.clear();
    for (const HudHelpRow& r : hud.help.rows)
    {
        m_impl->helpRows.push_back({r.keys, r.what, r.done});
    }

    const HudMatch& match = hud.match;
    m_impl->modeName = match.mode;
    m_impl->goal = match.goal;
    m_impl->clock = match.clock;
    m_impl->standing = match.standing;
    m_impl->banner = match.banner;
    m_impl->bannerSub = match.bannerSub;
    m_impl->boardVisible = match.scoreboard;
    m_impl->showCaptures = match.showCaptures;
    m_impl->showTeams = !match.teams.empty();
    m_impl->teams.clear();
    for (const HudTeam& t : match.teams)
    {
        m_impl->teams.push_back({t.name, CssColor(t.color), t.score, t.mine, t.flag});
    }
    auto toRow = [](const HudScoreRow& r)
    {
        return ScoreRow{r.name,
                        r.rankTier > 0 ? RankTierName(r.rankTier) : "",
                        CssColor(RankTierColor(r.rankTier)),
                        r.team,
                        CssColor(r.color),
                        r.score,
                        r.kills,
                        r.deaths,
                        r.captures,
                        r.me,
                        r.carrier,
                        r.alive};
    };
    m_impl->board.clear();
    for (const HudScoreRow& r : match.rows)
    {
        m_impl->board.push_back(toRow(r));
    }
    m_impl->sideVisible = match.sideList && !match.scoreboard;
    m_impl->side.clear();
    for (const HudScoreRow& r : match.side)
    {
        m_impl->side.push_back(toRow(r));
    }

    for (MessageRow& msg : m_impl->messages)
    {
        msg.age += dt;
        msg.opacity = std::clamp((MESSAGE_LIFETIME - msg.age) / 1.0f, 0.0f, 1.0f);
    }
    std::erase_if(m_impl->messages,
                  [](const MessageRow& msg)
                  {
                      return msg.age >= MESSAGE_LIFETIME;
                  });
    // Chat lines stay in the list (the open chat line shows them all) and fade from view.
    for (std::size_t i = 0; i < m_impl->chat.size(); ++i)
    {
        ChatRow& row = m_impl->chat[i];
        row.age += dt;
        const bool recent = i + CHAT_ROWS_SHOWN >= m_impl->chat.size();
        row.opacity = m_impl->chatShowAll ? 1.0f
                      : recent            ? std::clamp((CHAT_LIFETIME - row.age) / 2.0f, 0.0f, 1.0f)
                                          : 0.0f;
    }
    for (auto& track : m_impl->hudTrackers)
    {
        track();
    }
    m_impl->context->Update();
    // The newest friends chat in view (the lines are laid out by now).
    if (m_impl->scrollConversation && FriendsOpen())
    {
        if (Rml::Element* messages = m_impl->friendsDoc->GetElementById("messages"))
        {
            messages->SetScrollTop(messages->GetScrollHeight());
            m_impl->scrollConversation = false;
        }
    }
}

void Ui::PushMessage(std::string text, MessageKind kind)
{
    const char* k = kind == MessageKind::GOOD ? "good" : kind == MessageKind::BAD ? "bad" : "info";
    m_impl->messages.push_back({std::move(text), k});
    if (m_impl->messages.size() > MAX_MESSAGES)
    {
        m_impl->messages.erase(m_impl->messages.begin());
    }
}

void Ui::PushChat(std::string who, std::string whoColor, std::string text, std::string textColor)
{
    // An empty colour isn't valid CSS: RmlUi would complain on every update.
    if (whoColor.empty())
    {
        whoColor = "#ffffff";
    }
    if (textColor.empty())
    {
        textColor = "#e8eef2";
    }
    m_impl->chat.push_back({std::move(who), std::move(whoColor), std::move(text), std::move(textColor)});
    if (m_impl->chat.size() > MAX_CHAT_ROWS)
    {
        m_impl->chat.erase(m_impl->chat.begin());
    }
}

void Ui::OpenChat(std::string prefill)
{
    if (!m_impl->chatDoc)
    {
        return;
    }
    m_impl->chatDoc->Show();
    if (auto* input = dynamic_cast<Rml::ElementFormControlInput*>(m_impl->chatDoc->GetElementById("line")))
    {
        input->SetValue(prefill);
        input->Focus();
        const int end = static_cast<int>(prefill.size());
        input->SetSelectionRange(end, end);
    }
    m_impl->chatShowAll = true;
}

void Ui::CloseChat()
{
    if (!m_impl->chatDoc)
    {
        return;
    }
    if (auto* input = dynamic_cast<Rml::ElementFormControlInput*>(m_impl->chatDoc->GetElementById("line")))
    {
        input->SetValue("");
        input->Blur();
    }
    m_impl->chatDoc->Hide();
    m_impl->chatShowAll = false;
}

bool Ui::ChatOpen() const
{
    return m_impl->chatDoc && m_impl->chatDoc->IsVisible();
}

std::optional<std::string> Ui::TakeChatLine()
{
    return std::exchange(m_impl->chatLine, std::nullopt);
}

void Ui::SetDefs(const sim::Defs& defs)
{
    CloseLoadout();
    m_impl->editor.reset(); // it refers to the old ones
    m_impl->defs = &defs;
}

void Ui::OpenLoadout(const sim::Loadout& current, std::string applyNote)
{
    if (!m_impl->loadoutDoc)
    {
        return;
    }
    m_impl->editor = std::make_unique<game::LoadoutEditor>(*m_impl->defs, current);
    m_impl->applyNote = std::move(applyNote);
    m_impl->RefreshLoadout();
    m_impl->loadoutDoc->Show(Rml::ModalFlag::Modal);
}

void Ui::CloseLoadout()
{
    if (m_impl->loadoutDoc)
    {
        m_impl->loadoutDoc->Hide();
    }
}

bool Ui::LoadoutOpen() const
{
    return m_impl->loadoutDoc && m_impl->loadoutDoc->IsVisible();
}

std::optional<sim::Loadout> Ui::TakeLoadoutChoice()
{
    return std::exchange(m_impl->choice, std::nullopt);
}

void Ui::ShowMainMenu(const MainMenuState& s)
{
    m_impl->menuName = s.name;
    m_impl->menuAddress = s.address;
    m_impl->recent.assign(s.recent.begin(), s.recent.end());
    m_impl->menuMaps.assign(s.maps.begin(), s.maps.end());
    m_impl->offlineMap = s.offlineMap;
    m_impl->offlineMode = s.offlineMode;
    m_impl->botMap = s.botMap;
    m_impl->botMode = s.botMode;
    m_impl->botSkill = s.botSkill;
    m_impl->botCount = std::to_string(s.botCount);
    m_impl->menuStatus = s.status;
    m_impl->menuStatusBad = s.statusBad;
    m_impl->menuBusy = s.busy;
    m_impl->menuNoAuth = s.noAuth;
    m_impl->menuModel.DirtyAllVariables();
    m_impl->menuDoc->Show();
}

void Ui::SetMainMenuStatus(std::string status, bool bad, bool busy)
{
    m_impl->menuStatus = std::move(status);
    m_impl->menuStatusBad = bad;
    m_impl->menuBusy = busy;
    m_impl->menuModel.DirtyAllVariables();
}

void Ui::SetAccount(const AccountState& a)
{
    m_impl->accountEnabled = a.enabled;
    m_impl->accountName = a.name;
    m_impl->accountProviders.assign(a.providers.begin(), a.providers.end());
    m_impl->accountNote = a.note;
    m_impl->accountNoteBad = a.noteBad;
    m_impl->accountWaiting = a.waiting;
    m_impl->menuServers.clear();
    for (std::size_t i = 0; i < a.servers.size(); ++i)
    {
        m_impl->menuServers.push_back(
            {static_cast<int>(i), a.servers[i].name, a.servers[i].detail, a.servers[i].official});
    }
    m_impl->serversNote = a.serversNote;
    m_impl->quickplay = a.quickplay;
    m_impl->quickplayNote = a.quickplayNote;
    m_impl->menuModel.DirtyAllVariables();
}

void Ui::HideMainMenu()
{
    m_impl->menuDoc->Hide();
}

bool Ui::MainMenuOpen() const
{
    return m_impl->menuDoc && m_impl->menuDoc->IsVisible();
}

void Ui::ShowGameMenu(std::string where, bool online, bool inLobby)
{
    m_impl->where = std::move(where);
    m_impl->online = online;
    m_impl->inLobby = inLobby;
    m_impl->gameMenuModel.DirtyAllVariables();
    m_impl->gameMenuDoc->Show(Rml::ModalFlag::Modal);
}

void Ui::HideGameMenu()
{
    m_impl->gameMenuDoc->Hide();
}

bool Ui::GameMenuOpen() const
{
    return m_impl->gameMenuDoc && m_impl->gameMenuDoc->IsVisible();
}

void Ui::ShowRooms()
{
    m_impl->creating = false;
    m_impl->roomProblem.clear();
    m_impl->roomsModel.DirtyAllVariables();
    m_impl->roomsDoc->Show(Rml::ModalFlag::Modal);
}

void Ui::HideRooms()
{
    m_impl->roomsDoc->Hide();
}

bool Ui::RoomsOpen() const
{
    return m_impl->roomsDoc && m_impl->roomsDoc->IsVisible();
}

void Ui::SetRooms(const RoomBrowserState& s)
{
    m_impl->server = s.server;
    m_impl->roomsInLobby = s.inLobby;
    m_impl->rooms.clear();
    for (const RoomRow& r : s.rooms)
    {
        m_impl->rooms.push_back({static_cast<int>(r.id), r.name, r.detail, r.players, r.mine, r.permanent, r.full});
    }
    m_impl->canCreate = s.canCreate;
    m_impl->roomMaps.assign(s.maps.begin(), s.maps.end());
    m_impl->roomModes.clear();
    for (const RoomModeChoice& mode : s.modes)
    {
        m_impl->roomModes.push_back({std::to_string(mode.id), mode.name});
    }
    // Keep the scripts already picked.
    std::vector<ScriptRowModel> scripts;
    for (const std::string& id : s.scripts)
    {
        bool selected = false;
        for (const ScriptRowModel& old : m_impl->roomScripts)
        {
            selected = selected || (old.id == id && old.selected);
        }
        const auto slash = id.find_last_of('/');
        scripts.push_back({id, slash == std::string::npos ? id : id.substr(slash + 1), selected});
    }
    m_impl->roomScripts = std::move(scripts);
    m_impl->maxBots = s.maxBots;
    m_impl->suggestedName = s.suggestedName;
    if (!s.canCreate)
    {
        m_impl->creating = false;
    }
    m_impl->roomsModel.DirtyAllVariables();
}

void Ui::SetRoomProblem(std::string problem)
{
    m_impl->roomProblem = std::move(problem);
    m_impl->roomsModel.DirtyVariable("problem");
}

void Ui::ShowFriends()
{
    m_impl->scrollConversation = true;
    m_impl->friendsModel.DirtyAllVariables();
    m_impl->friendsDoc->Show(Rml::ModalFlag::Modal);
}

void Ui::HideFriends()
{
    m_impl->friendsDoc->Hide();
}

bool Ui::FriendsOpen() const
{
    return m_impl->friendsDoc && m_impl->friendsDoc->IsVisible();
}

void Ui::SetFriends(const FriendsState& s)
{
    m_impl->friendsConnected = s.connected;
    m_impl->appearOffline = s.appearOffline;
    m_impl->friendRows.clear();
    for (const FriendRow& f : s.friends)
    {
        m_impl->friendRows.push_back({f.id, f.name, f.status, f.online, f.unread});
    }
    const auto people = [](const std::vector<PersonRow>& from, std::vector<PersonRowModel>& to)
    {
        to.clear();
        for (const PersonRow& p : from)
        {
            to.push_back({p.id, p.name});
        }
    };
    people(s.incoming, m_impl->incomingRows);
    people(s.outgoing, m_impl->outgoingRows);
    people(s.blocked, m_impl->blockedRows);
    if (s.selected != m_impl->selectedFriend || s.conversation.size() != m_impl->conversation.size())
    {
        m_impl->scrollConversation = true;
    }
    m_impl->selectedFriend = s.selected;
    m_impl->selectedName = s.selectedName;
    m_impl->selectedStatus = s.selectedStatus;
    m_impl->conversation.clear();
    for (const FriendChatRow& l : s.conversation)
    {
        m_impl->conversation.push_back({l.who, l.text, l.mine, l.system});
    }
    m_impl->friendsNote = s.note;
    m_impl->friendsNoteBad = s.noteBad;
    // add_name and say are what the player is typing: left alone.
    m_impl->friendsModel.DirtyVariable("connected");
    m_impl->friendsModel.DirtyVariable("appear_offline");
    m_impl->friendsModel.DirtyVariable("friends");
    m_impl->friendsModel.DirtyVariable("incoming");
    m_impl->friendsModel.DirtyVariable("outgoing");
    m_impl->friendsModel.DirtyVariable("blocked");
    m_impl->friendsModel.DirtyVariable("selected");
    m_impl->friendsModel.DirtyVariable("selected_name");
    m_impl->friendsModel.DirtyVariable("selected_status");
    m_impl->friendsModel.DirtyVariable("conversation");
    m_impl->friendsModel.DirtyVariable("note");
    m_impl->friendsModel.DirtyVariable("note_bad");
}

const char* RankTierName(int tier)
{
    static constexpr const char* NAMES[] = {"Unranked", "Bronze", "Silver", "Gold", "Platinum", "Diamond"};
    return NAMES[std::clamp(tier, 0, 5)];
}

glm::vec3 RankTierColor(int tier)
{
    static constexpr glm::vec3 COLORS[] = {{0.55f, 0.6f, 0.64f},  {0.79f, 0.54f, 0.32f}, {0.76f, 0.8f, 0.83f},
                                           {0.94f, 0.78f, 0.29f}, {0.44f, 0.84f, 0.79f}, {0.56f, 0.72f, 1.0f}};
    return COLORS[std::clamp(tier, 0, 5)];
}

void Ui::ShowStats()
{
    m_impl->statsModel.DirtyAllVariables();
    m_impl->statsDoc->Show(Rml::ModalFlag::Modal);
}

void Ui::HideStats()
{
    m_impl->statsDoc->Hide();
}

bool Ui::StatsOpen() const
{
    return m_impl->statsDoc && m_impl->statsDoc->IsVisible();
}

void Ui::SetStats(const StatsState& s)
{
    m_impl->statsLoading = s.loading;
    m_impl->seasons.assign(s.seasons.begin(), s.seasons.end());
    m_impl->season = s.season;
    m_impl->seasonInfo = s.seasonInfo;
    m_impl->hasMine = s.hasMine;
    m_impl->tierName = RankTierName(s.tier);
    m_impl->tierColor = CssColor(RankTierColor(s.tier));
    m_impl->headline = s.headline;
    m_impl->placement = s.placement;
    m_impl->mine.clear();
    for (const StatsLine& l : s.mine)
    {
        m_impl->mine.push_back({l.label, l.value});
    }
    m_impl->leaders.clear();
    for (const StatsLeaderRow& r : s.leaders)
    {
        m_impl->leaders.push_back({std::to_string(r.place), r.name, RankTierName(r.tier),
                                   CssColor(RankTierColor(r.tier)), r.rating, r.matches, r.wins, r.mine});
    }
    m_impl->statsNote = s.note;
    m_impl->statsNoteBad = s.noteBad;
    m_impl->statsModel.DirtyAllVariables();
}

void Ui::SetStatsAvailable(bool available)
{
    m_impl->statsAvailable = available;
    m_impl->gameMenuModel.DirtyVariable("stats_available");
    m_impl->menuModel.DirtyVariable("stats_available");
}

void Ui::ShowSettings()
{
    m_impl->capturing = -1;
    m_impl->settingsModel.DirtyAllVariables();
    m_impl->settingsDoc->Show(Rml::ModalFlag::Modal);
}

void Ui::HideSettings()
{
    m_impl->StopCapture();
    m_impl->settingsDoc->Hide();
}

bool Ui::SettingsOpen() const
{
    return m_impl->settingsDoc && m_impl->settingsDoc->IsVisible();
}

void Ui::SetSettings(const SettingsState& s)
{
    m_impl->sensitivity = s.sensitivity;
    m_impl->fieldOfView = s.fieldOfView;
    m_impl->invertMouse = s.invertMouse;
    m_impl->fullscreen = s.fullscreen;
    m_impl->vsync = s.vsync;
    m_impl->vsyncChoice = s.vsyncChoice;
    m_impl->settingsNote = s.note;
    m_impl->logFile = s.logFile;
    m_impl->logFolder = s.logFolder;
    m_impl->keyRows.clear();
    for (const SettingsKeyRow& k : s.keys)
    {
        const auto shown = [](const std::string& key)
        {
            return key.empty() ? Rml::String("-") : Rml::String(key);
        };
        const int first = static_cast<int>(static_cast<std::size_t>(k.action) * game::KEYS_PER_ACTION);
        m_impl->keyRows.push_back({k.name, shown(k.keys[0]), shown(k.keys[1]), first, first + 1});
    }
    m_impl->settingsModel.DirtyAllVariables();
}

void Ui::SetGraphicsQuality(std::string label)
{
    m_impl->graphics = std::move(label);
    m_impl->settingsModel.DirtyVariable("graphics");
}

void Ui::SetEffectSwitches(bool bloom, bool fxaa, bool ssao, bool lights, bool decals)
{
    m_impl->fxBloom = bloom;
    m_impl->fxFxaa = fxaa;
    m_impl->fxSsao = ssao;
    m_impl->fxLights = lights;
    m_impl->fxDecals = decals;
    for (const char* name : {"fx_bloom", "fx_fxaa", "fx_ssao", "fx_lights", "fx_decals"})
    {
        m_impl->settingsModel.DirtyVariable(name);
    }
}

void Ui::SetVolumes(int master, int effects, int engines, int ui)
{
    m_impl->volMaster = master;
    m_impl->volEffects = effects;
    m_impl->volEngines = engines;
    m_impl->volInterface = ui;
    for (const char* name : {"vol_master", "vol_effects", "vol_engines", "vol_interface"})
    {
        m_impl->settingsModel.DirtyVariable(name);
    }
}

void Ui::SetFriendsAvailable(bool available)
{
    m_impl->friendsAvailable = available;
    m_impl->gameMenuModel.DirtyVariable("friends_available");
}

bool Ui::OverlayOpen() const
{
    return LoadoutOpen() || MainMenuOpen() || GameMenuOpen() || RoomsOpen() || ChatOpen() || FriendsOpen() ||
           StatsOpen() || SettingsOpen();
}

std::vector<UiAction> Ui::TakeActions()
{
    return std::exchange(m_impl->actions, {});
}

} // namespace tg::ui
