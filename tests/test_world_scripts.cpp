// Scripts in the game (Phase 7 milestone 3): the World raising events and
// asking hooks, the game's queries and actions, layered loading, HUD messages
// reaching the right players, and script errors logged without flooding.

#include "core/Json.h"
#include "core/Paths.h"
#include "game/ClientSession.h"
#include "game/Protocol.h"
#include "game/ServerRoom.h"
#include "net/Messages.h"
#include "net/Net.h"
#include "script/Program.h"
#include "script/Runtime.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/MapBinary.h"
#include "sim/RoomScripts.h"
#include "sim/World.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <map>

using namespace tg;
using namespace tg::sim;

namespace
{

constexpr float DT = 1.0f / 60.0f;
using Inputs = std::map<std::string, Json>;

const Defs& GetDefs()
{
    static const Defs d = []
    {
        const auto dir = FindDataDir();
        REQUIRE_MESSAGE(dir, "data/ directory not found");
        std::string error;
        auto loaded = LoadDefs(*dir, &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    return d;
}

Json At(glm::vec3 p, float yaw = 0.0f)
{
    return {{"position", {p.x, p.y, p.z}}, {"yaw", yaw}};
}

// 200x200 open arena: team 0 spawns at z = -60 with its flag at z = -80,
// team 1 spawns at z = +60 with its flag at z = +80. Extra entities go after those.
Map Arena(Json extra = Json::array())
{
    Json entities = Json::array({
        {{"id", Guid::Generate()}, {"transform", At({0, 0, -60})}, {"spawn", {{"team", 0}}}},
        {{"id", Guid::Generate()}, {"transform", At({0, 0, 60}, 180)}, {"spawn", {{"team", 1}}}},
        {{"id", Guid::Generate()}, {"transform", At({0, 0, -80})}, {"flag", {{"team", 0}}}},
        {{"id", Guid::Generate()}, {"transform", At({0, 0, 80})}, {"flag", {{"team", 1}}}},
    });
    for (auto& e : extra)
    {
        entities.push_back(e);
    }
    std::string error;
    auto map = ParseMap({{"format", 2}, {"name", "arena"}, {"size", {200, 200}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);
    return *map;
}

WorldRules Rules(GameMode mode, float timeLimit = 0.0f)
{
    WorldRules r;
    r.mode = mode;
    r.teams = mode == GameMode::FREE_FOR_ALL ? 1 : 2;
    r.timeLimit = timeLimit;
    return r;
}

// Builds a script graph node by node.
struct Script
{
    Json nodes = Json::array();
    Json links = Json::array();
    Json vars = Json::array();
    int next = 0;

    std::string Add(const std::string& type, Inputs inputs = {}, const std::string& variable = {})
    {
        const std::string id = "n" + std::to_string(next++);
        Json n{{"id", id}, {"type", type}};
        if (!inputs.empty())
        {
            n["inputs"] = Json(inputs);
        }
        if (!variable.empty())
        {
            n["settings"] = Json::object({{"variable", variable}});
        }
        nodes.push_back(n);
        return id;
    }
    void Wire(const std::string& from, const std::string& to)
    {
        links.push_back({{"from", from}, {"to", to}});
    }
    void Var(const std::string& name, const std::string& type, const std::string& scope = "room")
    {
        vars.push_back({{"name", name}, {"type", type}, {"scope", scope}});
    }
    // event -> room variable `name` += 1
    void Count(const std::string& event, const std::string& name)
    {
        Var(name, "int");
        const auto e = Add(event);
        const auto get = Add("var.get", {}, name);
        const auto plus = Add("math.add", {{"b", 1}});
        const auto set = Add("var.set", {}, name);
        Wire(e + ".then", set + ".exec");
        Wire(get + ".value", plus + ".a");
        Wire(plus + ".result", set + ".value");
    }
    // event -> room variable `name` = the event's output `pin`
    void KeepValue(const std::string& event, const std::string& pin, const std::string& name, const std::string& type)
    {
        Var(name, type);
        const auto e = Add(event);
        const auto set = Add("var.set", {}, name);
        Wire(e + ".then", set + ".exec");
        Wire(e + "." + pin, set + ".value");
    }

    std::shared_ptr<const script::Program> Build(const std::string& name = "test", const Map* map = nullptr) const
    {
        const Json g{{"format", 1}, {"name", name}, {"variables", vars}, {"nodes", nodes}, {"links", links}};
        script::CheckOptions check;
        script::CompileOptions options;
        if (map)
        {
            check.entityExists = [map](const Guid& id)
            {
                return std::any_of(map->entities.begin(), map->entities.end(),
                                   [&](const MapEntity& e)
                                   {
                                       return e.id == id;
                                   });
            };
            options.entityIndex = [map](const Guid& id) -> std::optional<int>
            {
                for (std::size_t i = 0; i < map->entities.size(); ++i)
                {
                    if (map->entities[i].id == id)
                    {
                        return static_cast<int>(i);
                    }
                }
                return std::nullopt;
            };
        }
        const script::CheckResult checked = script::CheckGraph(g, check);
        std::string text;
        for (const auto& d : checked.diagnostics)
        {
            text += d.Text() + "\n";
        }
        REQUIRE_MESSAGE(checked.Ok(), text);
        script::CompileResult r = script::Compile(checked, options);
        for (const auto& d : r.diagnostics)
        {
            text += d.Text() + "\n";
        }
        REQUIRE_MESSAGE(r.program, text);
        return std::make_shared<const script::Program>(std::move(*r.program));
    }
};

// `layer` counts the test's own scripts: the runtime's layer 0 is the mode's rules.
int IntVar(const World& w, const char* name, std::size_t layer = 0)
{
    REQUIRE(w.ScriptRuntime());
    return w.ScriptRuntime()->GetVariable(layer + 1, name).i;
}

script::Value ValueVar(const World& w, const char* name, std::size_t layer = 0)
{
    REQUIRE(w.ScriptRuntime());
    return w.ScriptRuntime()->GetVariable(layer + 1, name);
}

void Idle(World& w, int ticks)
{
    for (int i = 0; i < ticks; ++i)
    {
        w.Step(DT);
    }
}

// Puts the victim 12 m in front of the shooter and fires until it dies.
bool Shoot(World& w, std::uint32_t shooter, std::uint32_t victim)
{
    const glm::vec3 from = w.FindTank(shooter)->position;
    w.SetTankState(shooter, from, 0.0f);
    w.SetTankState(victim, from + glm::vec3(0.0f, 0.0f, 12.0f), 0.0f);
    for (int i = 0; i < 1200 && w.FindTank(victim)->alive; ++i)
    {
        TankInput fire;
        fire.fire = true;
        w.SetInput(shooter, fire);
        w.SetInput(victim, {});
        w.Step(DT);
    }
    w.SetInput(shooter, {});
    return !w.FindTank(victim)->alive;
}

std::uint32_t AddTank(World& w, int team)
{
    const std::uint32_t id = w.AddTank("medium", "blaster", team);
    REQUIRE(id != 0);
    return id;
}

} // namespace

TEST_CASE("The world raises script events")
{
    Script s;
    for (const char* e :
         {"match_started", "match_ended", "time_limit", "tick", "player_joined", "player_left", "tank_spawned",
          "tank_damaged", "tank_destroyed", "pickup_collected", "flag_touched", "flag_base_touched"})
    {
        s.Count(std::string("event.") + e, e);
    }
    s.KeepValue("event.tank_destroyed", "killer", "killer", "tank");
    s.KeepValue("event.tank_destroyed", "victim", "victim", "tank");
    s.KeepValue("event.flag_touched", "flag", "touchedFlag", "flag");
    s.KeepValue("event.flag_base_touched", "team", "baseTeam", "team");
    s.KeepValue("event.pickup_collected", "kind", "pickupKind", "string");
    s.KeepValue("event.match_ended", "winner_team", "winner", "team");

    const Map map = Arena();
    World w(GetDefs(), map, Rules(GameMode::CAPTURE_THE_FLAG, 60.0f));
    w.SetScripts({s.Build()});
    const std::uint32_t red = AddTank(w, 0);
    const std::uint32_t blue = AddTank(w, 1);
    CHECK(IntVar(w, "player_joined") == 0); // heard of at the next step
    w.Step(DT);
    CHECK(IntVar(w, "match_started") == 1);
    CHECK(IntVar(w, "player_joined") == 2);
    CHECK(IntVar(w, "tank_spawned") == 2);
    CHECK(IntVar(w, "tick") == 1);

    REQUIRE(Shoot(w, red, blue));
    CHECK(IntVar(w, "tank_damaged") >= 1);
    CHECK(IntVar(w, "tank_destroyed") == 1);
    CHECK(ValueVar(w, "killer").TankId() == red);
    CHECK(ValueVar(w, "victim").TankId() == blue);

    // Red drives onto the blue flag: the script hears the touch, the stock rules take the flag.
    w.SetTankState(red, {0, 0, 80}, 0.0f);
    w.Step(DT);
    CHECK(IntVar(w, "flag_touched") >= 1);
    CHECK(ValueVar(w, "touchedFlag").i == 1);
    CHECK(w.Flags()[1].state == Flag::State::CARRIED);
    CHECK(IntVar(w, "flag_base_touched") >= 1); // standing on blue's base
    CHECK(ValueVar(w, "baseTeam").i == 1);

    // A dropped pickup.
    w.SetTankState(red, {30, 0, 0}, 0.0f);
    Idle(w, 1);
    const int before = IntVar(w, "pickup_collected");
    w.SpawnPickup(PickupType::AMMO, {30, 0, 0}); // useless to a blaster: not collected
    Idle(w, 2);
    CHECK(IntVar(w, "pickup_collected") == before);

    // The clock runs out: time_limit first, then the stock rules end the match.
    REQUIRE(w.Match().elapsed < 50.0f);
    Idle(w, static_cast<int>((60.0f - w.Match().elapsed) / DT) + 5);
    CHECK(IntVar(w, "time_limit") == 1);
    CHECK(IntVar(w, "match_ended") == 1);
    CHECK_FALSE(w.Playing());
    CHECK(ValueVar(w, "winner").i == -1); // nobody scored

    // A new match: variables start over, then count again.
    Idle(w, static_cast<int>(GetDefs().match.intermission / DT) + 5);
    CHECK(w.Playing());
    CHECK(IntVar(w, "match_started") == 1);
    CHECK(IntVar(w, "tank_spawned") == 2);
    CHECK(IntVar(w, "player_joined") == 0);

    // Leaving: heard at once, while the tank still exists.
    w.RemoveTank(blue);
    CHECK(IntVar(w, "player_left") == 1);
    CHECK(w.ScriptErrorCount() == 0);
}

TEST_CASE("Script hooks: damage, pickups and loadouts, layered")
{
    const Map map = Arena();
    // Base: damage halved, no armor pickups, no refits.
    Script base;
    {
        const auto h = base.Add("hook.damage");
        const auto half = base.Add("math.multiply", {{"b", 0.5}});
        const auto ret = base.Add("hook.return");
        base.Wire(h + ".then", ret + ".exec");
        base.Wire(h + ".amount", half + ".a");
        base.Wire(half + ".result", ret + ".value");

        const auto p = base.Add("hook.allow_pickup");
        const auto isArmor = base.Add("compare.not_equal", {{"b", "armor"}});
        const auto ret2 = base.Add("hook.return");
        base.Wire(p + ".then", ret2 + ".exec");
        base.Wire(p + ".kind", isArmor + ".a");
        base.Wire(isArmor + ".result", ret2 + ".value");

        const auto l = base.Add("hook.allow_loadout");
        const auto ret3 = base.Add("hook.return", {{"value", false}});
        base.Wire(l + ".then", ret3 + ".exec");
    }
    // Override: whatever the base says, plus 1.
    Script over;
    {
        const auto h = over.Add("hook.damage");
        const auto prev = over.Add("hook.call_previous");
        const auto plus = over.Add("math.add", {{"b", 1}});
        const auto ret = over.Add("hook.return");
        over.Wire(h + ".then", prev + ".exec");
        over.Wire(prev + ".then", ret + ".exec");
        over.Wire(prev + ".result", plus + ".a");
        over.Wire(plus + ".result", ret + ".value");
    }
    // On joining, each tank takes 40 damage (through the hooks).
    Script hurt;
    {
        const auto j = hurt.Add("event.player_joined");
        const auto d = hurt.Add("tank.damage", {{"amount", 40}});
        hurt.Wire(j + ".then", d + ".exec");
        hurt.Wire(j + ".tank", d + ".tank");
    }

    World w(GetDefs(), map, Rules(GameMode::TEAM_DEATHMATCH));
    w.SetScripts({hurt.Build("hurt"), base.Build("base"), over.Build("over")});
    const std::uint32_t red = AddTank(w, 0);
    w.Step(DT);
    const Tank* t = w.FindTank(red);
    CHECK(t->hitPoints == doctest::Approx(t->stats.maxHitPoints - 21.0f)); // 40 / 2 + 1
    const auto damaged = std::find_if(w.Events().begin(), w.Events().end(),
                                      [](const SimEvent& e)
                                      {
                                          return e.type == SimEvent::Type::TANK_DAMAGED;
                                      });
    REQUIRE(damaged != w.Events().end());
    CHECK(damaged->amount == doctest::Approx(21.0f));

    // Real shots go through the hook as well: each hit is half the weapon's damage, plus 1.
    const std::uint32_t blue = AddTank(w, 1);
    w.Step(DT);
    const float full = GetDefs().FindWeapon("blaster")->damage;
    bool hitHalved = false;
    for (int i = 0; i < 600 && !hitHalved; ++i)
    {
        w.SetTankState(red, {0, 0, 0}, 0.0f);
        w.SetTankState(blue, {0, 0, 12}, 0.0f);
        TankInput fire;
        fire.fire = true;
        w.SetInput(red, fire);
        w.Step(DT);
        for (const SimEvent& e : w.Events())
        {
            if (e.type == SimEvent::Type::TANK_DAMAGED && e.a == blue)
            {
                hitHalved = e.amount == doctest::Approx(full * 0.5f + 1.0f);
            }
        }
    }
    w.SetInput(red, {});
    CHECK(hitHalved);

    // Armor is refused by the hook; the tank stays hurt.
    const glm::vec3 spot{40, 0, 0};
    w.SetTankState(red, spot, 0.0f);
    Idle(w, 1);
    const std::size_t pickups = w.Pickups().size();
    w.SpawnPickup(PickupType::ARMOR, spot);
    Idle(w, 3);
    CHECK(w.Pickups().size() == pickups + 1);
    CHECK(w.FindTank(red)->hitPoints < w.FindTank(red)->stats.maxHitPoints);

    // Loadouts are refused.
    CHECK(w.RequestLoadout(red, GetDefs().DefaultLoadout("light")) == LoadoutChange::REFUSED);

    // A hook answering 0 cancels the damage: no damage event at all.
    Script zero;
    {
        const auto h = zero.Add("hook.damage");
        const auto ret = zero.Add("hook.return", {{"value", 0}});
        zero.Wire(h + ".then", ret + ".exec");
    }
    World calm(GetDefs(), map, Rules(GameMode::TEAM_DEATHMATCH));
    calm.SetScripts({hurt.Build("hurt"), zero.Build("zero")});
    const std::uint32_t c = AddTank(calm, 0);
    calm.Step(DT);
    CHECK(calm.FindTank(c)->hitPoints == calm.FindTank(c)->stats.maxHitPoints);
    CHECK(std::none_of(calm.Events().begin(), calm.Events().end(),
                       [](const SimEvent& e)
                       {
                           return e.type == SimEvent::Type::TANK_DAMAGED;
                       }));
}

TEST_CASE("Script actions: scores, messages, flags, pickups, tanks and the match")
{
    const Map map = Arena();
    // On match_started, in order: the actions under test, on the first tank
    // in the room (red) and the second (blue).
    Script s;
    const auto start = s.Add("event.match_started");
    const auto seq = s.Add("flow.sequence");
    s.Wire(start + ".then", seq + ".exec");
    const auto all = s.Add("tanks.all");
    const auto first = s.Add("list.get", {{"index", 0}});
    const auto second = s.Add("list.get", {{"index", 1}});
    s.Wire(all + ".result", first + ".list");
    s.Wire(all + ".result", second + ".list");
    std::string last = seq + ".then1";
    auto then = [&](const std::string& node)
    {
        s.Wire(last, node + ".exec");
        last = node + ".then";
    };
    // Scores.
    const auto addTeam = s.Add("score.add_team", {{"team", 0}, {"amount", 3}});
    then(addTeam);
    const auto setTeam = s.Add("score.set_team", {{"team", 1}, {"value", 7}});
    then(setTeam);
    const auto addTank = s.Add("score.add_tank", {{"amount", 2}});
    s.Wire(first + ".result", addTank + ".tank");
    then(addTank);
    const auto addStat = s.Add("score.add_stat", {{"stat", "captures"}, {"amount", 4}});
    s.Wire(first + ".result", addStat + ".tank");
    then(addStat);
    // Messages: to all, to blue, to red by name.
    const auto toAll = s.Add("message.all", {{"text", "go!"}});
    then(toAll);
    const auto toTeam = s.Add("message.team", {{"team", 1}, {"text", "blue only"}});
    then(toTeam);
    const auto name = s.Add("tank.name");
    s.Wire(first + ".result", name + ".tank");
    const auto hello = s.Add("text.join", {{"a", "hi "}});
    s.Wire(name + ".result", hello + ".b");
    const auto toTank = s.Add("message.tank");
    s.Wire(first + ".result", toTank + ".tank");
    s.Wire(hello + ".result", toTank + ".text");
    then(toTank);
    // Flags: red gets blue's flag, then it is dropped at (5, 0, 5).
    const auto blueFlag = s.Add("flag.of_team", {{"team", 1}});
    const auto attach = s.Add("flag.attach");
    s.Wire(blueFlag + ".result", attach + ".flag");
    s.Wire(first + ".result", attach + ".tank");
    then(attach);
    s.Var("carrying", "bool");
    const auto carried = s.Add("tank.carried_flag");
    s.Wire(first + ".result", carried + ".tank");
    const auto keepCarrying = s.Add("var.set", {}, "carrying");
    s.Wire(carried + ".carrying", keepCarrying + ".value");
    then(keepCarrying);
    const auto drop = s.Add("flag.drop", {{"position", Json::array({5, 0, 5})}});
    s.Wire(blueFlag + ".result", drop + ".flag");
    then(drop);
    // Red's own flag is dropped where it is (no position), then sent home.
    const auto redFlag = s.Add("flag.of_team", {{"team", 0}});
    const auto drop2 = s.Add("flag.drop");
    s.Wire(redFlag + ".result", drop2 + ".flag");
    then(drop2);
    const auto home = s.Add("flag.send_home");
    s.Wire(redFlag + ".result", home + ".flag");
    then(home);
    // A pickup, a heal after damage, and blue destroyed by red.
    const auto pickup = s.Add("pickup.spawn", {{"kind", "ammo"}, {"position", Json::array({50, 0, 50})}});
    then(pickup);
    const auto hit = s.Add("tank.damage", {{"amount", 30}});
    s.Wire(second + ".result", hit + ".tank");
    then(hit);
    const auto heal = s.Add("tank.heal", {{"amount", 10}});
    s.Wire(second + ".result", heal + ".tank");
    then(heal);
    s.Var("blueHealth", "float");
    const auto health = s.Add("tank.health");
    s.Wire(second + ".result", health + ".tank");
    const auto keepHealth = s.Add("var.set", {}, "blueHealth");
    s.Wire(health + ".result", keepHealth + ".value");
    then(keepHealth);
    const auto destroy = s.Add("tank.destroy");
    s.Wire(second + ".result", destroy + ".tank");
    s.Wire(first + ".result", destroy + ".attacker");
    then(destroy);
    s.Count("event.tank_destroyed", "destroyed");
    s.KeepValue("event.tank_destroyed", "killer", "killer", "tank");

    World w(GetDefs(), map, Rules(GameMode::CAPTURE_THE_FLAG));
    w.SetScripts({s.Build()});
    const std::uint32_t red = AddTank(w, 0);
    const std::uint32_t blue = AddTank(w, 1);
    w.SetTankName(red, "Ann");
    w.Step(DT);

    CHECK(w.Match().teamScores[0] == 3);
    CHECK(w.Match().teamScores[1] == 7);
    CHECK(w.FindTank(red)->score == 3); // 2 from the script, 1 for the kill (stock scoring, until milestone 4)
    CHECK(w.FindTank(red)->captures == 4);

    const auto messages = w.TakeScriptMessages();
    REQUIRE(messages.size() == 3);
    CHECK(messages[0].to == ScriptMessage::To::ALL);
    CHECK(messages[0].text == "go!");
    CHECK(messages[1].to == ScriptMessage::To::TEAM);
    CHECK(messages[1].team == 1);
    CHECK(messages[2].to == ScriptMessage::To::TANK);
    CHECK(messages[2].tank == red);
    CHECK(messages[2].text == "hi Ann");
    CHECK(w.TakeScriptMessages().empty());

    CHECK(ValueVar(w, "carrying").AsBool());
    CHECK(w.Flags()[1].state == Flag::State::DROPPED);
    CHECK(w.Flags()[1].position == glm::vec3(5, 0, 5));
    CHECK(w.Flags()[0].state == Flag::State::HOME);
    CHECK(std::any_of(w.Pickups().begin(), w.Pickups().end(),
                      [](const Pickup& p)
                      {
                          return p.position == glm::vec3(50, 0, 50) && p.type == PickupType::AMMO;
                      }));
    CHECK(ValueVar(w, "blueHealth").f == doctest::Approx(w.FindTank(blue)->stats.maxHitPoints - 20.0f));
    CHECK_FALSE(w.FindTank(blue)->alive);
    CHECK(IntVar(w, "destroyed") == 1);
    CHECK(ValueVar(w, "killer").TankId() == red);
    CHECK(w.FindTank(red)->kills == 1); // the stock scoring still runs (until milestone 4)
    CHECK(w.ScriptErrorCount() == 0);

    // match.end: with a winner, waits for a safe point, then intermission.
    Script ender;
    {
        const auto e = ender.Add("event.tick");
        const auto end = ender.Add("match.end", {{"winner_team", 1}});
        ender.Wire(e + ".then", end + ".exec");
        ender.Count("event.match_ended", "ended");
        ender.KeepValue("event.match_ended", "winner_team", "winner", "team");
    }
    World shortMatch(GetDefs(), map, Rules(GameMode::TEAM_DEATHMATCH));
    shortMatch.SetScripts({ender.Build()});
    AddTank(shortMatch, 0);
    shortMatch.Step(DT);
    CHECK_FALSE(shortMatch.Playing());
    CHECK(shortMatch.Match().winnerTeam == 1);
    CHECK(IntVar(shortMatch, "ended") == 1);
    CHECK(ValueVar(shortMatch, "winner").i == 1);
    Idle(shortMatch, 10);
    CHECK(IntVar(shortMatch, "ended") == 1); // tick doesn't run in the intermission
}

TEST_CASE("Scripts see map triggers and drive movers")
{
    const Guid door = Guid::Generate();
    const Guid zone = Guid::Generate();
    Json doorEntity{{"id", door},
                    {"name", "door"},
                    {"transform", At({30, 0, 0})},
                    {"shape", {{"type", "box"}, {"size", {6, 4, 1}}}},
                    {"mover",
                     {{"mode", "triggered"},
                      {"path", Json::array({{{"time", 0}, {"position", {0, 0, 0}}, {"yaw", 0}},
                                            {{"time", 1}, {"position", {0, 5, 0}}, {"yaw", 0}}})},
                      {"hold", 1}}}};
    Json zoneEntity{{"id", zone},
                    {"name", "plaza"},
                    {"transform", At({-30, 0, 0})},
                    {"trigger", {{"size", {8, 4, 8}}, {"team", -1}, {"movers", Json::array()}}}};
    const Map map = Arena(Json::array({doorEntity, zoneEntity}));

    Script s;
    s.Count("event.trigger_entered", "entered");
    s.Count("event.trigger_left", "left");
    s.KeepValue("event.trigger_entered", "trigger", "zone", "entity");
    {
        // Entering opens the door (it is linked to no trigger in the map); leaving closes it.
        const auto e = s.Add("event.trigger_entered");
        const auto open = s.Add("mover.start", {{"mover", door.ToString()}});
        s.Wire(e + ".then", open + ".exec");
        const auto l = s.Add("event.trigger_left");
        const auto close = s.Add("mover.stop", {{"mover", door.ToString()}});
        s.Wire(l + ".then", close + ".exec");
        // Every tick: is the first tank in the zone? and where is the door?
        s.Var("inside", "bool");
        s.Var("doorAt", "vec3");
        s.Var("zoneName", "string");
        const auto tick = s.Add("event.tick");
        const auto seq = s.Add("flow.sequence");
        s.Wire(tick + ".then", seq + ".exec");
        const auto all = s.Add("tanks.all");
        const auto first = s.Add("list.get", {{"index", 0}});
        s.Wire(all + ".result", first + ".list");
        const auto in = s.Add("tank.in_trigger", {{"trigger", zone.ToString()}});
        s.Wire(first + ".result", in + ".tank");
        const auto setIn = s.Add("var.set", {}, "inside");
        s.Wire(in + ".result", setIn + ".value");
        s.Wire(seq + ".then1", setIn + ".exec");
        const auto where = s.Add("entity.position", {{"entity", door.ToString()}});
        const auto setAt = s.Add("var.set", {}, "doorAt");
        s.Wire(where + ".result", setAt + ".value");
        s.Wire(seq + ".then2", setAt + ".exec");
        const auto nm = s.Add("entity.name", {{"entity", zone.ToString()}});
        const auto setName = s.Add("var.set", {}, "zoneName");
        s.Wire(nm + ".result", setName + ".value");
        s.Wire(seq + ".then3", setName + ".exec");
    }

    World w(GetDefs(), map, Rules(GameMode::TEAM_DEATHMATCH));
    w.SetScripts({s.Build("doors", &map)});
    const std::uint32_t id = AddTank(w, 0);
    w.SetTankState(id, {0, 0, 0}, 0.0f);
    Idle(w, 2);
    CHECK(IntVar(w, "entered") == 0);
    CHECK_FALSE(ValueVar(w, "inside").AsBool());
    CHECK(ValueVar(w, "zoneName").Str() == "plaza");
    REQUIRE(w.Movers().size() == 1);
    CHECK_FALSE(w.Movers()[0].state.running);

    w.SetTankState(id, {-30, 0, 0}, 0.0f);
    Idle(w, 2);
    CHECK(IntVar(w, "entered") == 1);
    CHECK(ValueVar(w, "zone").i == 5); // the zone is the map's sixth entity
    CHECK(ValueVar(w, "inside").AsBool());
    CHECK(w.Movers()[0].state.running);
    Idle(w, 90); // opened and holding
    CHECK(ValueVar(w, "doorAt").v.y == doctest::Approx(5.0f));

    w.SetTankState(id, {0, 0, 0}, 0.0f);
    Idle(w, 2);
    CHECK(IntVar(w, "left") == 1);
    Idle(w, 30); // closing at once, instead of holding (smoothly: early in the room's life, too)
    CHECK(ValueVar(w, "doorAt").v.y > 1.0f);
    CHECK(ValueVar(w, "doorAt").v.y < 4.0f);
    Idle(w, 40);
    CHECK(ValueVar(w, "doorAt").v.y == doctest::Approx(0.0f));
    CHECK_FALSE(w.Movers()[0].state.running);
    CHECK(w.ScriptErrorCount() == 0);
}

TEST_CASE("Script errors are logged without flooding; messages are capped")
{
    const Map map = Arena();
    // Every tick: a loop that never ends (over the run's budget), and 20 messages.
    Script s;
    const auto tick = s.Add("event.tick");
    const auto seq = s.Add("flow.sequence");
    s.Wire(tick + ".then", seq + ".exec");
    const auto loop = s.Add("flow.for_each");
    const auto all = s.Add("tanks.all");
    s.Wire(all + ".result", loop + ".list");
    s.Wire(seq + ".then1", loop + ".exec");
    const auto inner = s.Add("flow.for_each");
    s.Wire(all + ".result", inner + ".list");
    s.Wire(loop + ".body", inner + ".exec");
    const auto inner2 = s.Add("flow.for_each");
    const auto many = s.Add("tanks.all");
    s.Wire(many + ".result", inner2 + ".list");
    s.Wire(inner + ".body", inner2 + ".exec");
    const auto noop = s.Add("score.add_team", {{"team", 0}, {"amount", 0}});
    s.Wire(inner2 + ".body", noop + ".exec");
    const auto tick2 = s.Add("event.tick"); // a second handler: the first one's run is stopped
    const auto many2 = s.Add("flow.for_each");
    s.Wire(tick2 + ".then", many2 + ".exec");
    const auto twenty = s.Add("tanks.all");
    s.Wire(twenty + ".result", many2 + ".list");
    const auto say = s.Add("message.all", {{"text", "spam"}});
    s.Wire(many2 + ".body", say + ".exec");

    World w(GetDefs(), map, Rules(GameMode::TEAM_DEATHMATCH));
    w.SetScripts({s.Build("runaway")});
    std::vector<std::string> lines;
    w.SetScriptLog(
        [&](bool error, const std::string& line)
        {
            if (error)
            {
                lines.push_back(line);
            }
        });
    for (int i = 0; i < 30; ++i)
    {
        AddTank(w, i % 2); // 30 tanks: 27000 loop bodies a tick
    }
    Idle(w, static_cast<int>(12.0f / DT)); // 12 seconds
    CHECK(w.ScriptErrorCount() > 700);
    // Each distinct error at most every 10 s: twice in 12 s (the second says how many were held back).
    const auto budget = std::count_if(lines.begin(), lines.end(),
                                      [](const std::string& l)
                                      {
                                          return l.find("instructions in one run") != std::string::npos;
                                      });
    const auto capped = std::count_if(lines.begin(), lines.end(),
                                      [](const std::string& l)
                                      {
                                          return l.find("messages in one tick") != std::string::npos;
                                      });
    CHECK(budget == 2);
    CHECK(capped == 2);
    CHECK(std::any_of(lines.begin(), lines.end(),
                      [](const std::string& l)
                      {
                          return l.find("more times") != std::string::npos;
                      }));
    CHECK(lines.front().find("script 'runaway'") == 0);
    // At most 8 messages a tick got through, and the game went on.
    CHECK(w.TakeScriptMessages().size() == MAX_SCRIPT_MESSAGES_PER_TICK * static_cast<std::size_t>(12.0f / DT));
    CHECK(w.Playing());
}

TEST_CASE("Scripts use the world's random numbers")
{
    const Map map = Arena();
    Script s;
    s.Var("roll", "int");
    const auto e = s.Add("event.match_started");
    const auto r = s.Add("math.random_int", {{"min", 0}, {"max", 1000000}});
    const auto set = s.Add("var.set", {}, "roll");
    s.Wire(e + ".then", set + ".exec");
    s.Wire(r + ".result", set + ".value");
    const auto program = s.Build();
    auto roll = [&]
    {
        World w(GetDefs(), map, Rules(GameMode::TEAM_DEATHMATCH));
        w.SetScripts({program});
        AddTank(w, 0);
        AddTank(w, 1);
        Idle(w, 3);
        return IntVar(w, "roll");
    };
    const int a = roll();
    CHECK(a == roll());
    CHECK(a != 0);
}

TEST_CASE("The stock rules are the mode's script")
{
    for (int mode = 0; mode < GAME_MODE_COUNT; ++mode)
    {
        REQUIRE(GetDefs().modeScripts[static_cast<std::size_t>(mode)]);
    }
    CHECK(GetDefs().modeScripts[static_cast<std::size_t>(GameMode::CAPTURE_THE_FLAG)]->name == "Capture the flag");

    // Red shoots blue until blue is destroyed; returns red's kills and red's team score.
    auto duel = [](World& w)
    {
        const std::uint32_t red = AddTank(w, 0);
        const std::uint32_t blue = AddTank(w, 1);
        for (int i = 0; i < 1200 && w.FindTank(blue)->deaths == 0 && w.FindTank(blue)->alive; ++i)
        {
            w.SetTankState(red, {0, 0, 0}, 0.0f);
            w.SetTankState(blue, {0, 0, 12}, 0.0f);
            TankInput fire;
            fire.fire = true;
            w.SetInput(red, fire);
            w.Step(DT);
        }
        w.SetInput(red, {});
        Idle(w, 1);
        return std::pair{w.FindTank(red)->kills, w.Match().teamScores[0]};
    };

    // Every World runs its mode's rules from the start, under any scripts it is given.
    World scored(GetDefs(), Arena(), Rules(GameMode::TEAM_DEATHMATCH));
    REQUIRE(scored.ScriptRuntime());
    CHECK(scored.ScriptRuntime()->Layers() == 1);
    CHECK(duel(scored) == std::pair{1, 1});

    // Without them (client prediction), nothing scores and nobody wins.
    WorldRules bare = Rules(GameMode::TEAM_DEATHMATCH);
    bare.modeScript = false;
    World unscored(GetDefs(), Arena(), bare);
    CHECK_FALSE(unscored.ScriptRuntime());
    CHECK(duel(unscored) == std::pair{0, 0});

    // The clock running out: the leading team wins, a level score is a draw.
    World timed(GetDefs(), Arena(), Rules(GameMode::TEAM_DEATHMATCH, 1.0f));
    timed.SetScripts({});
    AddTank(timed, 0);
    AddTank(timed, 1);
    timed.SetTeamScore(1, 2);
    Idle(timed, 70);
    CHECK_FALSE(timed.Playing());
    CHECK(timed.Match().winnerTeam == 1);
    World level(GetDefs(), Arena(), Rules(GameMode::CAPTURE_THE_FLAG, 60.0f));
    AddTank(level, 0);
    AddTank(level, 1);
    Idle(level, 1);
    level.EndMatchNow();
    CHECK_FALSE(level.Playing());
    CHECK(level.Match().winnerTeam == -1);
}

// The room's map and override scripts, as a server loads them.
std::vector<std::shared_ptr<const script::Program>> RoomScripts(const Map& map, const std::string& mapName,
                                                                const std::vector<std::string>& overrides)
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    std::string error;
    auto scripts = LoadRoomScripts(*dir, map, mapName, overrides, &error);
    REQUIRE_MESSAGE(scripts, error);
    return ProgramsOf(*scripts);
}

bool Said(const std::vector<ScriptMessage>& messages, std::string_view text)
{
    return std::any_of(messages.begin(), messages.end(),
                       [&](const ScriptMessage& m)
                       {
                           return m.text.find(text) != std::string::npos;
                       });
}

TEST_CASE("Shipped scripts: Gatehouse's hill, kill points, sudden death")
{
    SUBCASE("King of the hill on Gatehouse")
    {
        const auto dir = FindDataDir();
        REQUIRE(dir);
        std::string error;
        const auto compiled = CompileMapFile(*dir / "maps" / "gatehouse.json", &error);
        REQUIRE_MESSAGE(compiled, error);
        World w(GetDefs(), compiled->map, Rules(GameMode::FREE_FOR_ALL));
        const auto scripts = RoomScripts(compiled->map, "gatehouse", {});
        REQUIRE(scripts.size() == 1);
        CHECK(scripts[0]->name == "King of the hill");
        w.SetScripts(scripts);
        const std::uint32_t top = AddTank(w, 0);
        const std::uint32_t below = AddTank(w, 0);
        Idle(w, 1);
        w.SetTankState(top, {0.0f, 6.3f, 0.0f}, 0.0f);
        w.SetTankState(below, {-50.0f, 0.0f, -40.0f}, 0.0f);
        std::vector<ScriptMessage> messages;
        for (int i = 0; i < static_cast<int>(5.5f / DT); ++i)
        {
            w.Step(DT);
            for (ScriptMessage& m : w.TakeScriptMessages())
            {
                messages.push_back(std::move(m));
            }
        }
        CHECK(w.FindTank(top)->position.y > 6.0f);
        CHECK(w.FindTank(top)->score == 1);
        CHECK(w.FindTank(below)->score == 0);
        CHECK(Said(messages, "You are on the hill"));
        CHECK(Said(messages, "Holding the hill: +1"));
        CHECK(w.ScriptErrorCount() == 0);
    }

    SUBCASE("The Juggernaut on Crossroads")
    {
        World w(GetDefs(), Arena(), Rules(GameMode::FREE_FOR_ALL));
        const auto scripts = RoomScripts(Arena(), "crossroads", {});
        REQUIRE(scripts.size() == 1);
        CHECK(scripts[0]->name == "Juggernaut");
        w.SetScripts(scripts);
        const std::uint32_t a = AddTank(w, 0);
        const std::uint32_t b = AddTank(w, 0);
        const std::uint32_t c = AddTank(w, 0);
        const auto awayAndAlive = [&](std::uint32_t id, glm::vec3 at)
        {
            for (int i = 0; i < 1200 && !w.FindTank(id)->alive; ++i)
            {
                w.Step(DT);
            }
            REQUIRE(w.FindTank(id)->alive);
            w.SetTankState(id, at, 0.0f);
        };
        const auto messagesSince = [&]
        {
            return w.TakeScriptMessages();
        };

        // The first kill crowns the killer, with a bonus point (1 for the kill, 1 more).
        awayAndAlive(c, {40, 0, 40});
        REQUIRE(Shoot(w, a, b));
        auto said1 = messagesSince();
        CHECK(Said(said1, "is the Juggernaut"));
        CHECK(w.FindTank(a)->score == 2);

        // The Juggernaut's own kills score as usual and crown nobody.
        awayAndAlive(b, {-40, 0, -40});
        REQUIRE(Shoot(w, a, c));
        CHECK_FALSE(Said(messagesSince(), "is the Juggernaut"));
        CHECK(w.FindTank(a)->score == 3);

        // Destroying the Juggernaut takes the crown, and the bonus.
        awayAndAlive(c, {40, 0, 40});
        REQUIRE(Shoot(w, c, a));
        CHECK(Said(messagesSince(), "is the Juggernaut"));
        CHECK(w.FindTank(c)->score == 2);
        CHECK(w.FindTank(a)->score == 3);

        // Anyone else's kills are just kills.
        awayAndAlive(a, {-40, 0, 40});
        REQUIRE(Shoot(w, b, a));
        CHECK_FALSE(Said(messagesSince(), "is the Juggernaut"));
        CHECK(w.FindTank(b)->score == 1);
        CHECK(w.ScriptErrorCount() == 0);
    }

    SUBCASE("Kill points: an enemy kill is worth 2, for the team too")
    {
        World w(GetDefs(), Arena(), Rules(GameMode::TEAM_DEATHMATCH));
        w.SetScripts(RoomScripts(Arena(), "arena", {"examples/kill_points"}));
        const std::uint32_t red = AddTank(w, 0);
        const std::uint32_t blue = AddTank(w, 1);
        for (int i = 0; i < 1200 && w.FindTank(blue)->deaths == 0; ++i)
        {
            w.SetTankState(red, {0, 0, 0}, 0.0f);
            w.SetTankState(blue, {0, 0, 12}, 0.0f);
            TankInput fire;
            fire.fire = true;
            w.SetInput(red, fire);
            w.Step(DT);
        }
        CHECK(w.FindTank(red)->kills == 1);
        CHECK(w.FindTank(red)->score == 2);
        CHECK(w.Match().teamScores[0] == 2);
    }

    SUBCASE("Sudden death: a level match plays on until someone leads")
    {
        World w(GetDefs(), Arena(), Rules(GameMode::TEAM_DEATHMATCH, 1.0f));
        w.SetScripts(RoomScripts(Arena(), "arena", {"examples/sudden_death"}));
        AddTank(w, 0);
        AddTank(w, 1);
        std::vector<ScriptMessage> messages;
        for (int i = 0; i < 180; ++i)
        {
            w.Step(DT);
            for (ScriptMessage& m : w.TakeScriptMessages())
            {
                messages.push_back(std::move(m));
            }
        }
        CHECK(w.Playing());
        CHECK(std::count_if(messages.begin(), messages.end(),
                            [](const ScriptMessage& m)
                            {
                                return m.text.find("Sudden death") != std::string::npos;
                            }) == 1);
        w.SetTeamScore(1, 1);
        Idle(w, 2);
        CHECK_FALSE(w.Playing());
        CHECK(w.Match().winnerTeam == 1);

        // A match with a leader at the limit ends as usual.
        World led(GetDefs(), Arena(), Rules(GameMode::TEAM_DEATHMATCH, 1.0f));
        led.SetScripts(RoomScripts(Arena(), "arena", {"examples/sudden_death"}));
        AddTank(led, 0);
        AddTank(led, 1);
        led.SetTeamScore(0, 2);
        Idle(led, 70);
        CHECK_FALSE(led.Playing());
        CHECK(led.Match().winnerTeam == 0);
        CHECK(w.ScriptErrorCount() == 0);
    }
}

TEST_CASE("In the lobby tanks fight, but nothing scores and it never ends")
{
    World w(GetDefs(), Arena(), Rules(GameMode::LOBBY, 1.0f));
    CHECK(w.Rules().mode == GameMode::LOBBY);
    CHECK(w.Rules().teams == 1);
    const std::uint32_t red = AddTank(w, 0);
    const std::uint32_t blue = AddTank(w, 0);
    bool destroyed = false;
    bool back = false; // respawned
    for (int i = 0; i < 1200; ++i)
    {
        w.SetTankState(red, {0, 0, 0}, 0.0f);
        if (w.FindTank(blue)->alive)
        {
            back = back || destroyed;
            w.SetTankState(blue, {0, 0, 12}, 0.0f);
        }
        TankInput fire;
        fire.fire = true;
        w.SetInput(red, fire);
        w.Step(DT);
        for (const SimEvent& e : w.Events())
        {
            destroyed = destroyed || e.type == SimEvent::Type::TANK_DESTROYED;
        }
    }
    CHECK(destroyed);
    CHECK(back);
    CHECK(w.FindTank(blue)->deaths == 0);
    CHECK(w.FindTank(red)->kills == 0);
    CHECK(w.FindTank(red)->score == 0);
    CHECK(w.ScriptErrorCount() == 0);
    CHECK(w.Playing()); // long past its "time limit": the lobby's script never ends a match
}

TEST_CASE("Room scripts load in layers")
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    const Map map = Arena();
    std::string error;
    auto none = LoadRoomScripts(*dir, map, "arena", {}, &error);
    REQUIRE_MESSAGE(none, error);
    const auto stock = none->size(); // the arena has no map script

    auto withOverride = LoadRoomScripts(*dir, map, "arena", {"examples/kill_streak"}, &error);
    REQUIRE_MESSAGE(withOverride, error);
    REQUIRE(withOverride->size() == stock + 1);
    CHECK(withOverride->back().layer == RoomScript::Layer::OVERRIDE);
    CHECK(withOverride->back().name == "Kill streak");
    CHECK(withOverride->back().file.stem() == "kill_streak");
    CHECK(withOverride->back().program);

    CHECK_FALSE(LoadRoomScripts(*dir, map, "arena", {"examples/nope"}, &error));
    CHECK(error.find("no script") != std::string::npos);
    CHECK_FALSE(LoadRoomScripts(*dir, map, "arena", {"../defs/modes"}, &error));
    CHECK(error.find("not a script name") != std::string::npos);

    // Shared functions come with the script (and are watched with it), but don't run by themselves.
    CHECK(withOverride->back().imports.empty());
    auto importing = LoadRoomScripts(*dir, map, "arena", {"modes/tdm"}, &error);
    REQUIRE_MESSAGE(importing, error);
    REQUIRE(importing->back().imports.size() == 1);
    CHECK(std::filesystem::equivalent(importing->back().imports[0], script::ScriptPath(*dir, "functions/team_leader")));
    CHECK_FALSE(LoadRoomScripts(*dir, map, "arena", {"functions/team_leader"}, &error));
    CHECK(error.find("import it into a script") != std::string::npos);
}

TEST_CASE("Script messages reach the right players")
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    std::string error;
    auto compiled = CompileMapFile(*dir / "maps" / "proving_ground.json", &error);
    REQUIRE_MESSAGE(compiled, error);
    const auto hash = game::HashGameContent(*dir, sim::Defs{}, *compiled);
    REQUIRE(hash);

    // Welcome each player by name, tell their team, and greet everyone at the start.
    Script s;
    const auto joined = s.Add("event.player_joined");
    const auto seq = s.Add("flow.sequence");
    s.Wire(joined + ".then", seq + ".exec");
    const auto name = s.Add("tank.name");
    s.Wire(joined + ".tank", name + ".tank");
    const auto text = s.Add("text.join", {{"a", "welcome "}});
    s.Wire(name + ".result", text + ".b");
    const auto toTank = s.Add("message.tank");
    s.Wire(joined + ".tank", toTank + ".tank");
    s.Wire(text + ".result", toTank + ".text");
    s.Wire(seq + ".then1", toTank + ".exec");
    const auto team = s.Add("tank.team");
    s.Wire(joined + ".tank", team + ".tank");
    const auto toTeam = s.Add("message.team", {{"text", "a teammate joined"}});
    s.Wire(team + ".result", toTeam + ".team");
    s.Wire(seq + ".then2", toTeam + ".exec");
    const auto start = s.Add("event.match_started");
    const auto toAll = s.Add("message.all", {{"text", "fight!"}});
    s.Wire(start + ".then", toAll + ".exec");

    game::RoomConfig config{"proving_ground", *hash};
    config.scripts = {s.Build("greeter")};
    game::ServerRoom room(GetDefs(), compiled->map, config);
    std::map<std::uint32_t, std::vector<std::string>> received;
    auto pump = [&]
    {
        for (const auto& packet : room.TakeOutgoing())
        {
            if (net::PeekType(packet.bytes) == net::MessageType::HUD_MESSAGE)
            {
                const auto m = net::DecodeHudMessage(packet.bytes);
                REQUIRE(m);
                CHECK(packet.reliable);
                received[packet.clientId].push_back(m->text);
            }
        }
    };
    auto join = [&](std::uint32_t id, const std::string& player)
    {
        room.OnConnect(id);
        net::Hello hello;
        hello.protocolVersion = net::PROTOCOL_VERSION;
        hello.playerName = player;
        hello.loadout = game::ToWire(GetDefs().DefaultLoadout("medium"));
        room.OnPacket(id, net::Encode(hello));
        room.OnPacket(id, net::Encode(net::Ready{}));
    };
    join(1, "Ann");
    join(2, "Bo");
    room.AddBot("medium"); // greeted too, but has no screen
    room.Tick();
    pump();
    // Ann is red, Bo blue, the bot red.
    CHECK(received[1] == std::vector<std::string>{"fight!", "welcome Ann", "a teammate joined", "a teammate joined"});
    CHECK(received[2] == std::vector<std::string>{"fight!", "welcome Bo", "a teammate joined"});
    room.Tick();
    pump();
    CHECK(received[1].size() == 4);

    // The client side keeps them for the game to show.
    net::Hello hello;
    hello.protocolVersion = net::PROTOCOL_VERSION;
    game::ClientSession session(GetDefs(), hello);
    session.OnPacket(net::Encode(net::HudMessage{"hello there"}));
    CHECK(session.TakeHudMessages() == std::vector<std::string>{"hello there"});
    CHECK(session.TakeHudMessages().empty());
    // Too long or damaged packets are refused.
    CHECK_FALSE(net::DecodeHudMessage(net::Encode(net::Ready{})));
    auto truncated = net::Encode(net::HudMessage{"abc"});
    truncated.pop_back();
    CHECK_FALSE(net::DecodeHudMessage(truncated));
    CHECK(net::DecodeHudMessage(net::Encode(net::HudMessage{std::string(2000, 'x')}))->text.size() ==
          net::MAX_HUD_MESSAGE_LENGTH);
}
