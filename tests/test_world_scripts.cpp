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

namespace {

constexpr float kDt = 1.0f / 60.0f;
using Inputs = std::map<std::string, Json>;

const Defs& defs()
{
    static const Defs d = [] {
        const auto dir = findDataDir();
        REQUIRE_MESSAGE(dir, "data/ directory not found");
        std::string error;
        auto loaded = loadDefs(*dir, &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    return d;
}

Json at(glm::vec3 p, float yaw = 0.0f)
{
    return {{"position", {p.x, p.y, p.z}}, {"yaw", yaw}};
}

// 200x200 open arena: team 0 spawns at z = -60 with its flag at z = -80,
// team 1 spawns at z = +60 with its flag at z = +80. Extra entities go after those.
Map arena(Json extra = Json::array())
{
    Json entities = Json::array({
        {{"id", Guid::generate()}, {"transform", at({0, 0, -60})}, {"spawn", {{"team", 0}}}},
        {{"id", Guid::generate()}, {"transform", at({0, 0, 60}, 180)}, {"spawn", {{"team", 1}}}},
        {{"id", Guid::generate()}, {"transform", at({0, 0, -80})}, {"flag", {{"team", 0}}}},
        {{"id", Guid::generate()}, {"transform", at({0, 0, 80})}, {"flag", {{"team", 1}}}},
    });
    for (auto& e : extra)
        entities.push_back(e);
    std::string error;
    auto map = parseMap({{"format", 2}, {"name", "arena"}, {"size", {200, 200}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);
    return *map;
}

WorldRules rules(GameMode mode, float timeLimit = 0.0f)
{
    WorldRules r;
    r.mode = mode;
    r.teams = mode == GameMode::FreeForAll ? 1 : 2;
    r.timeLimit = timeLimit;
    return r;
}

// Builds a script graph node by node.
struct Script {
    Json nodes = Json::array();
    Json links = Json::array();
    Json vars = Json::array();
    int next = 0;

    std::string add(const std::string& type, Inputs inputs = {}, const std::string& variable = {})
    {
        const std::string id = "n" + std::to_string(next++);
        Json n{{"id", id}, {"type", type}};
        if (!inputs.empty())
            n["inputs"] = Json(inputs);
        if (!variable.empty())
            n["settings"] = Json::object({{"variable", variable}});
        nodes.push_back(n);
        return id;
    }
    void wire(const std::string& from, const std::string& to) { links.push_back({{"from", from}, {"to", to}}); }
    void var(const std::string& name, const std::string& type, const std::string& scope = "room")
    {
        vars.push_back({{"name", name}, {"type", type}, {"scope", scope}});
    }
    // event -> room variable `name` += 1
    void count(const std::string& event, const std::string& name)
    {
        var(name, "int");
        const auto e = add(event);
        const auto get = add("var.get", {}, name);
        const auto plus = add("math.add", {{"b", 1}});
        const auto set = add("var.set", {}, name);
        wire(e + ".then", set + ".exec");
        wire(get + ".value", plus + ".a");
        wire(plus + ".result", set + ".value");
    }
    // event -> room variable `name` = the event's output `pin`
    void keep(const std::string& event, const std::string& pin, const std::string& name, const std::string& type)
    {
        var(name, type);
        const auto e = add(event);
        const auto set = add("var.set", {}, name);
        wire(e + ".then", set + ".exec");
        wire(e + "." + pin, set + ".value");
    }

    std::shared_ptr<const script::Program> build(const std::string& name = "test", const Map* map = nullptr) const
    {
        const Json g{{"format", 1}, {"name", name}, {"variables", vars}, {"nodes", nodes}, {"links", links}};
        script::CheckOptions check;
        script::CompileOptions options;
        if (map) {
            check.entityExists = [map](const Guid& id) {
                return std::any_of(map->entities.begin(), map->entities.end(), [&](const MapEntity& e) { return e.id == id; });
            };
            options.entityIndex = [map](const Guid& id) -> std::optional<int> {
                for (std::size_t i = 0; i < map->entities.size(); ++i)
                    if (map->entities[i].id == id)
                        return static_cast<int>(i);
                return std::nullopt;
            };
        }
        const script::CheckResult checked = script::checkGraph(g, check);
        std::string text;
        for (const auto& d : checked.diagnostics)
            text += d.text() + "\n";
        REQUIRE_MESSAGE(checked.ok(), text);
        script::CompileResult r = script::compile(checked, options);
        for (const auto& d : r.diagnostics)
            text += d.text() + "\n";
        REQUIRE_MESSAGE(r.program, text);
        return std::make_shared<const script::Program>(std::move(*r.program));
    }
};

// `layer` counts the test's own scripts: the runtime's layer 0 is the mode's rules.
int intVar(const World& w, const char* name, std::size_t layer = 0)
{
    REQUIRE(w.scriptRuntime());
    return w.scriptRuntime()->variable(layer + 1, name).i;
}

script::Value valueVar(const World& w, const char* name, std::size_t layer = 0)
{
    REQUIRE(w.scriptRuntime());
    return w.scriptRuntime()->variable(layer + 1, name);
}

void idle(World& w, int ticks)
{
    for (int i = 0; i < ticks; ++i)
        w.step(kDt);
}

// Puts the victim 12 m in front of the shooter and fires until it dies.
bool shoot(World& w, std::uint32_t shooter, std::uint32_t victim)
{
    const glm::vec3 from = w.findTank(shooter)->position;
    w.setTankState(shooter, from, 0.0f);
    w.setTankState(victim, from + glm::vec3(0.0f, 0.0f, 12.0f), 0.0f);
    for (int i = 0; i < 1200 && w.findTank(victim)->alive; ++i) {
        TankInput fire;
        fire.fire = true;
        w.setInput(shooter, fire);
        w.setInput(victim, {});
        w.step(kDt);
    }
    w.setInput(shooter, {});
    return !w.findTank(victim)->alive;
}

std::uint32_t tank(World& w, int team)
{
    const std::uint32_t id = w.addTank("medium", "blaster", team);
    REQUIRE(id != 0);
    return id;
}

} // namespace

TEST_CASE("The world raises script events")
{
    Script s;
    for (const char* e : {"match_started", "match_ended", "time_limit", "tick", "player_joined", "player_left",
                          "tank_spawned", "tank_damaged", "tank_destroyed", "pickup_collected", "flag_touched",
                          "flag_base_touched"})
        s.count(std::string("event.") + e, e);
    s.keep("event.tank_destroyed", "killer", "killer", "tank");
    s.keep("event.tank_destroyed", "victim", "victim", "tank");
    s.keep("event.flag_touched", "flag", "touchedFlag", "flag");
    s.keep("event.flag_base_touched", "team", "baseTeam", "team");
    s.keep("event.pickup_collected", "kind", "pickupKind", "string");
    s.keep("event.match_ended", "winner_team", "winner", "team");

    const Map map = arena();
    World w(defs(), map, rules(GameMode::CaptureTheFlag, 60.0f));
    w.setScripts({s.build()});
    const std::uint32_t red = tank(w, 0);
    const std::uint32_t blue = tank(w, 1);
    CHECK(intVar(w, "player_joined") == 0); // heard of at the next step
    w.step(kDt);
    CHECK(intVar(w, "match_started") == 1);
    CHECK(intVar(w, "player_joined") == 2);
    CHECK(intVar(w, "tank_spawned") == 2);
    CHECK(intVar(w, "tick") == 1);

    REQUIRE(shoot(w, red, blue));
    CHECK(intVar(w, "tank_damaged") >= 1);
    CHECK(intVar(w, "tank_destroyed") == 1);
    CHECK(valueVar(w, "killer").tankId() == red);
    CHECK(valueVar(w, "victim").tankId() == blue);

    // Red drives onto the blue flag: the script hears the touch, the stock rules take the flag.
    w.setTankState(red, {0, 0, 80}, 0.0f);
    w.step(kDt);
    CHECK(intVar(w, "flag_touched") >= 1);
    CHECK(valueVar(w, "touchedFlag").i == 1);
    CHECK(w.flags()[1].state == Flag::State::Carried);
    CHECK(intVar(w, "flag_base_touched") >= 1); // standing on blue's base
    CHECK(valueVar(w, "baseTeam").i == 1);

    // A dropped pickup.
    w.setTankState(red, {30, 0, 0}, 0.0f);
    idle(w, 1);
    const int before = intVar(w, "pickup_collected");
    w.spawnPickup(PickupType::Ammo, {30, 0, 0}); // useless to a blaster: not collected
    idle(w, 2);
    CHECK(intVar(w, "pickup_collected") == before);

    // The clock runs out: time_limit first, then the stock rules end the match.
    REQUIRE(w.match().elapsed < 50.0f);
    idle(w, static_cast<int>((60.0f - w.match().elapsed) / kDt) + 5);
    CHECK(intVar(w, "time_limit") == 1);
    CHECK(intVar(w, "match_ended") == 1);
    CHECK_FALSE(w.playing());
    CHECK(valueVar(w, "winner").i == -1); // nobody scored

    // A new match: variables start over, then count again.
    idle(w, static_cast<int>(defs().match.intermission / kDt) + 5);
    CHECK(w.playing());
    CHECK(intVar(w, "match_started") == 1);
    CHECK(intVar(w, "tank_spawned") == 2);
    CHECK(intVar(w, "player_joined") == 0);

    // Leaving: heard at once, while the tank still exists.
    w.removeTank(blue);
    CHECK(intVar(w, "player_left") == 1);
    CHECK(w.scriptErrorCount() == 0);
}

TEST_CASE("Script hooks: damage, pickups and loadouts, layered")
{
    const Map map = arena();
    // Base: damage halved, no armor pickups, no refits.
    Script base;
    {
        const auto h = base.add("hook.damage");
        const auto half = base.add("math.multiply", {{"b", 0.5}});
        const auto ret = base.add("hook.return");
        base.wire(h + ".then", ret + ".exec");
        base.wire(h + ".amount", half + ".a");
        base.wire(half + ".result", ret + ".value");

        const auto p = base.add("hook.allow_pickup");
        const auto isArmor = base.add("compare.not_equal", {{"b", "armor"}});
        const auto ret2 = base.add("hook.return");
        base.wire(p + ".then", ret2 + ".exec");
        base.wire(p + ".kind", isArmor + ".a");
        base.wire(isArmor + ".result", ret2 + ".value");

        const auto l = base.add("hook.allow_loadout");
        const auto ret3 = base.add("hook.return", {{"value", false}});
        base.wire(l + ".then", ret3 + ".exec");
    }
    // Override: whatever the base says, plus 1.
    Script over;
    {
        const auto h = over.add("hook.damage");
        const auto prev = over.add("hook.call_previous");
        const auto plus = over.add("math.add", {{"b", 1}});
        const auto ret = over.add("hook.return");
        over.wire(h + ".then", prev + ".exec");
        over.wire(prev + ".then", ret + ".exec");
        over.wire(prev + ".result", plus + ".a");
        over.wire(plus + ".result", ret + ".value");
    }
    // On joining, each tank takes 40 damage (through the hooks).
    Script hurt;
    {
        const auto j = hurt.add("event.player_joined");
        const auto d = hurt.add("tank.damage", {{"amount", 40}});
        hurt.wire(j + ".then", d + ".exec");
        hurt.wire(j + ".tank", d + ".tank");
    }

    World w(defs(), map, rules(GameMode::TeamDeathmatch));
    w.setScripts({hurt.build("hurt"), base.build("base"), over.build("over")});
    const std::uint32_t red = tank(w, 0);
    w.step(kDt);
    const Tank* t = w.findTank(red);
    CHECK(t->hitPoints == doctest::Approx(t->stats.maxHitPoints - 21.0f)); // 40 / 2 + 1
    const auto damaged = std::find_if(w.events().begin(), w.events().end(),
                                      [](const SimEvent& e) { return e.type == SimEvent::Type::TankDamaged; });
    REQUIRE(damaged != w.events().end());
    CHECK(damaged->amount == doctest::Approx(21.0f));

    // Real shots go through the hook as well: each hit is half the weapon's damage, plus 1.
    const std::uint32_t blue = tank(w, 1);
    w.step(kDt);
    const float full = defs().findWeapon("blaster")->damage;
    bool hitHalved = false;
    for (int i = 0; i < 600 && !hitHalved; ++i) {
        w.setTankState(red, {0, 0, 0}, 0.0f);
        w.setTankState(blue, {0, 0, 12}, 0.0f);
        TankInput fire;
        fire.fire = true;
        w.setInput(red, fire);
        w.step(kDt);
        for (const SimEvent& e : w.events())
            if (e.type == SimEvent::Type::TankDamaged && e.a == blue)
                hitHalved = e.amount == doctest::Approx(full * 0.5f + 1.0f);
    }
    w.setInput(red, {});
    CHECK(hitHalved);

    // Armor is refused by the hook; the tank stays hurt.
    const glm::vec3 spot{40, 0, 0};
    w.setTankState(red, spot, 0.0f);
    idle(w, 1);
    const std::size_t pickups = w.pickups().size();
    w.spawnPickup(PickupType::Armor, spot);
    idle(w, 3);
    CHECK(w.pickups().size() == pickups + 1);
    CHECK(w.findTank(red)->hitPoints < w.findTank(red)->stats.maxHitPoints);

    // Loadouts are refused.
    CHECK(w.requestLoadout(red, defs().defaultLoadout("light")) == LoadoutChange::Refused);

    // A hook answering 0 cancels the damage: no damage event at all.
    Script zero;
    {
        const auto h = zero.add("hook.damage");
        const auto ret = zero.add("hook.return", {{"value", 0}});
        zero.wire(h + ".then", ret + ".exec");
    }
    World calm(defs(), map, rules(GameMode::TeamDeathmatch));
    calm.setScripts({hurt.build("hurt"), zero.build("zero")});
    const std::uint32_t c = tank(calm, 0);
    calm.step(kDt);
    CHECK(calm.findTank(c)->hitPoints == calm.findTank(c)->stats.maxHitPoints);
    CHECK(std::none_of(calm.events().begin(), calm.events().end(),
                       [](const SimEvent& e) { return e.type == SimEvent::Type::TankDamaged; }));
}

TEST_CASE("Script actions: scores, messages, flags, pickups, tanks and the match")
{
    const Map map = arena();
    // On match_started, in order: the actions under test, on the first tank
    // in the room (red) and the second (blue).
    Script s;
    const auto start = s.add("event.match_started");
    const auto seq = s.add("flow.sequence");
    s.wire(start + ".then", seq + ".exec");
    const auto all = s.add("tanks.all");
    const auto first = s.add("list.get", {{"index", 0}});
    const auto second = s.add("list.get", {{"index", 1}});
    s.wire(all + ".result", first + ".list");
    s.wire(all + ".result", second + ".list");
    std::string last = seq + ".then1";
    auto then = [&](const std::string& node) {
        s.wire(last, node + ".exec");
        last = node + ".then";
    };
    // Scores.
    const auto addTeam = s.add("score.add_team", {{"team", 0}, {"amount", 3}});
    then(addTeam);
    const auto setTeam = s.add("score.set_team", {{"team", 1}, {"value", 7}});
    then(setTeam);
    const auto addTank = s.add("score.add_tank", {{"amount", 2}});
    s.wire(first + ".result", addTank + ".tank");
    then(addTank);
    const auto addStat = s.add("score.add_stat", {{"stat", "captures"}, {"amount", 4}});
    s.wire(first + ".result", addStat + ".tank");
    then(addStat);
    // Messages: to all, to blue, to red by name.
    const auto toAll = s.add("message.all", {{"text", "go!"}});
    then(toAll);
    const auto toTeam = s.add("message.team", {{"team", 1}, {"text", "blue only"}});
    then(toTeam);
    const auto name = s.add("tank.name");
    s.wire(first + ".result", name + ".tank");
    const auto hello = s.add("text.join", {{"a", "hi "}});
    s.wire(name + ".result", hello + ".b");
    const auto toTank = s.add("message.tank");
    s.wire(first + ".result", toTank + ".tank");
    s.wire(hello + ".result", toTank + ".text");
    then(toTank);
    // Flags: red gets blue's flag, then it is dropped at (5, 0, 5).
    const auto blueFlag = s.add("flag.of_team", {{"team", 1}});
    const auto attach = s.add("flag.attach");
    s.wire(blueFlag + ".result", attach + ".flag");
    s.wire(first + ".result", attach + ".tank");
    then(attach);
    s.var("carrying", "bool");
    const auto carried = s.add("tank.carried_flag");
    s.wire(first + ".result", carried + ".tank");
    const auto keepCarrying = s.add("var.set", {}, "carrying");
    s.wire(carried + ".carrying", keepCarrying + ".value");
    then(keepCarrying);
    const auto drop = s.add("flag.drop", {{"position", Json::array({5, 0, 5})}});
    s.wire(blueFlag + ".result", drop + ".flag");
    then(drop);
    // Red's own flag is dropped where it is (no position), then sent home.
    const auto redFlag = s.add("flag.of_team", {{"team", 0}});
    const auto drop2 = s.add("flag.drop");
    s.wire(redFlag + ".result", drop2 + ".flag");
    then(drop2);
    const auto home = s.add("flag.send_home");
    s.wire(redFlag + ".result", home + ".flag");
    then(home);
    // A pickup, a heal after damage, and blue destroyed by red.
    const auto pickup = s.add("pickup.spawn", {{"kind", "ammo"}, {"position", Json::array({50, 0, 50})}});
    then(pickup);
    const auto hit = s.add("tank.damage", {{"amount", 30}});
    s.wire(second + ".result", hit + ".tank");
    then(hit);
    const auto heal = s.add("tank.heal", {{"amount", 10}});
    s.wire(second + ".result", heal + ".tank");
    then(heal);
    s.var("blueHealth", "float");
    const auto health = s.add("tank.health");
    s.wire(second + ".result", health + ".tank");
    const auto keepHealth = s.add("var.set", {}, "blueHealth");
    s.wire(health + ".result", keepHealth + ".value");
    then(keepHealth);
    const auto destroy = s.add("tank.destroy");
    s.wire(second + ".result", destroy + ".tank");
    s.wire(first + ".result", destroy + ".attacker");
    then(destroy);
    s.count("event.tank_destroyed", "destroyed");
    s.keep("event.tank_destroyed", "killer", "killer", "tank");

    World w(defs(), map, rules(GameMode::CaptureTheFlag));
    w.setScripts({s.build()});
    const std::uint32_t red = tank(w, 0);
    const std::uint32_t blue = tank(w, 1);
    w.setTankName(red, "Ann");
    w.step(kDt);

    CHECK(w.match().teamScores[0] == 3);
    CHECK(w.match().teamScores[1] == 7);
    CHECK(w.findTank(red)->score == 3); // 2 from the script, 1 for the kill (stock scoring, until milestone 4)
    CHECK(w.findTank(red)->captures == 4);

    const auto messages = w.takeScriptMessages();
    REQUIRE(messages.size() == 3);
    CHECK(messages[0].to == ScriptMessage::To::All);
    CHECK(messages[0].text == "go!");
    CHECK(messages[1].to == ScriptMessage::To::Team);
    CHECK(messages[1].team == 1);
    CHECK(messages[2].to == ScriptMessage::To::Tank);
    CHECK(messages[2].tank == red);
    CHECK(messages[2].text == "hi Ann");
    CHECK(w.takeScriptMessages().empty());

    CHECK(valueVar(w, "carrying").asBool());
    CHECK(w.flags()[1].state == Flag::State::Dropped);
    CHECK(w.flags()[1].position == glm::vec3(5, 0, 5));
    CHECK(w.flags()[0].state == Flag::State::Home);
    CHECK(std::any_of(w.pickups().begin(), w.pickups().end(),
                      [](const Pickup& p) { return p.position == glm::vec3(50, 0, 50) && p.type == PickupType::Ammo; }));
    CHECK(valueVar(w, "blueHealth").f == doctest::Approx(w.findTank(blue)->stats.maxHitPoints - 20.0f));
    CHECK_FALSE(w.findTank(blue)->alive);
    CHECK(intVar(w, "destroyed") == 1);
    CHECK(valueVar(w, "killer").tankId() == red);
    CHECK(w.findTank(red)->kills == 1); // the stock scoring still runs (until milestone 4)
    CHECK(w.scriptErrorCount() == 0);

    // match.end: with a winner, waits for a safe point, then intermission.
    Script ender;
    {
        const auto e = ender.add("event.tick");
        const auto end = ender.add("match.end", {{"winner_team", 1}});
        ender.wire(e + ".then", end + ".exec");
        ender.count("event.match_ended", "ended");
        ender.keep("event.match_ended", "winner_team", "winner", "team");
    }
    World short_(defs(), map, rules(GameMode::TeamDeathmatch));
    short_.setScripts({ender.build()});
    tank(short_, 0);
    short_.step(kDt);
    CHECK_FALSE(short_.playing());
    CHECK(short_.match().winnerTeam == 1);
    CHECK(intVar(short_, "ended") == 1);
    CHECK(valueVar(short_, "winner").i == 1);
    idle(short_, 10);
    CHECK(intVar(short_, "ended") == 1); // tick doesn't run in the intermission
}

TEST_CASE("Scripts see map triggers and drive movers")
{
    const Guid door = Guid::generate();
    const Guid zone = Guid::generate();
    Json doorEntity{{"id", door},
                    {"name", "door"},
                    {"transform", at({30, 0, 0})},
                    {"shape", {{"type", "box"}, {"size", {6, 4, 1}}}},
                    {"mover",
                     {{"mode", "triggered"},
                      {"path", Json::array({{{"time", 0}, {"position", {0, 0, 0}}, {"yaw", 0}},
                                            {{"time", 1}, {"position", {0, 5, 0}}, {"yaw", 0}}})},
                      {"hold", 1}}}};
    Json zoneEntity{{"id", zone},
                    {"name", "plaza"},
                    {"transform", at({-30, 0, 0})},
                    {"trigger", {{"size", {8, 4, 8}}, {"team", -1}, {"movers", Json::array()}}}};
    const Map map = arena(Json::array({doorEntity, zoneEntity}));

    Script s;
    s.count("event.trigger_entered", "entered");
    s.count("event.trigger_left", "left");
    s.keep("event.trigger_entered", "trigger", "zone", "entity");
    {
        // Entering opens the door (it is linked to no trigger in the map); leaving closes it.
        const auto e = s.add("event.trigger_entered");
        const auto open = s.add("mover.start", {{"mover", door.toString()}});
        s.wire(e + ".then", open + ".exec");
        const auto l = s.add("event.trigger_left");
        const auto close = s.add("mover.stop", {{"mover", door.toString()}});
        s.wire(l + ".then", close + ".exec");
        // Every tick: is the first tank in the zone? and where is the door?
        s.var("inside", "bool");
        s.var("doorAt", "vec3");
        s.var("zoneName", "string");
        const auto tick = s.add("event.tick");
        const auto seq = s.add("flow.sequence");
        s.wire(tick + ".then", seq + ".exec");
        const auto all = s.add("tanks.all");
        const auto first = s.add("list.get", {{"index", 0}});
        s.wire(all + ".result", first + ".list");
        const auto in = s.add("tank.in_trigger", {{"trigger", zone.toString()}});
        s.wire(first + ".result", in + ".tank");
        const auto setIn = s.add("var.set", {}, "inside");
        s.wire(in + ".result", setIn + ".value");
        s.wire(seq + ".then1", setIn + ".exec");
        const auto where = s.add("entity.position", {{"entity", door.toString()}});
        const auto setAt = s.add("var.set", {}, "doorAt");
        s.wire(where + ".result", setAt + ".value");
        s.wire(seq + ".then2", setAt + ".exec");
        const auto nm = s.add("entity.name", {{"entity", zone.toString()}});
        const auto setName = s.add("var.set", {}, "zoneName");
        s.wire(nm + ".result", setName + ".value");
        s.wire(seq + ".then3", setName + ".exec");
    }

    World w(defs(), map, rules(GameMode::TeamDeathmatch));
    w.setScripts({s.build("doors", &map)});
    const std::uint32_t id = tank(w, 0);
    w.setTankState(id, {0, 0, 0}, 0.0f);
    idle(w, 2);
    CHECK(intVar(w, "entered") == 0);
    CHECK_FALSE(valueVar(w, "inside").asBool());
    CHECK(valueVar(w, "zoneName").str() == "plaza");
    REQUIRE(w.movers().size() == 1);
    CHECK_FALSE(w.movers()[0].state.running);

    w.setTankState(id, {-30, 0, 0}, 0.0f);
    idle(w, 2);
    CHECK(intVar(w, "entered") == 1);
    CHECK(valueVar(w, "zone").i == 5); // the zone is the map's sixth entity
    CHECK(valueVar(w, "inside").asBool());
    CHECK(w.movers()[0].state.running);
    idle(w, 90); // opened and holding
    CHECK(valueVar(w, "doorAt").v.y == doctest::Approx(5.0f));

    w.setTankState(id, {0, 0, 0}, 0.0f);
    idle(w, 2);
    CHECK(intVar(w, "left") == 1);
    idle(w, 30); // closing at once, instead of holding (smoothly: early in the room's life, too)
    CHECK(valueVar(w, "doorAt").v.y > 1.0f);
    CHECK(valueVar(w, "doorAt").v.y < 4.0f);
    idle(w, 40);
    CHECK(valueVar(w, "doorAt").v.y == doctest::Approx(0.0f));
    CHECK_FALSE(w.movers()[0].state.running);
    CHECK(w.scriptErrorCount() == 0);
}

TEST_CASE("Script errors are logged without flooding; messages are capped")
{
    const Map map = arena();
    // Every tick: a loop that never ends (over the run's budget), and 20 messages.
    Script s;
    const auto tick = s.add("event.tick");
    const auto seq = s.add("flow.sequence");
    s.wire(tick + ".then", seq + ".exec");
    const auto loop = s.add("flow.for_each");
    const auto all = s.add("tanks.all");
    s.wire(all + ".result", loop + ".list");
    s.wire(seq + ".then1", loop + ".exec");
    const auto inner = s.add("flow.for_each");
    s.wire(all + ".result", inner + ".list");
    s.wire(loop + ".body", inner + ".exec");
    const auto inner2 = s.add("flow.for_each");
    const auto many = s.add("tanks.all");
    s.wire(many + ".result", inner2 + ".list");
    s.wire(inner + ".body", inner2 + ".exec");
    const auto noop = s.add("score.add_team", {{"team", 0}, {"amount", 0}});
    s.wire(inner2 + ".body", noop + ".exec");
    const auto tick2 = s.add("event.tick"); // a second handler: the first one's run is stopped
    const auto many2 = s.add("flow.for_each");
    s.wire(tick2 + ".then", many2 + ".exec");
    const auto twenty = s.add("tanks.all");
    s.wire(twenty + ".result", many2 + ".list");
    const auto say = s.add("message.all", {{"text", "spam"}});
    s.wire(many2 + ".body", say + ".exec");

    World w(defs(), map, rules(GameMode::TeamDeathmatch));
    w.setScripts({s.build("runaway")});
    std::vector<std::string> lines;
    w.setScriptLog([&](bool error, const std::string& line) {
        if (error)
            lines.push_back(line);
    });
    for (int i = 0; i < 30; ++i)
        tank(w, i % 2); // 30 tanks: 27000 loop bodies a tick
    idle(w, static_cast<int>(12.0f / kDt)); // 12 seconds
    CHECK(w.scriptErrorCount() > 700);
    // Each distinct error at most every 10 s: twice in 12 s (the second says how many were held back).
    const auto budget = std::count_if(lines.begin(), lines.end(), [](const std::string& l) {
        return l.find("instructions in one run") != std::string::npos;
    });
    const auto capped = std::count_if(lines.begin(), lines.end(), [](const std::string& l) {
        return l.find("messages in one tick") != std::string::npos;
    });
    CHECK(budget == 2);
    CHECK(capped == 2);
    CHECK(std::any_of(lines.begin(), lines.end(),
                      [](const std::string& l) { return l.find("more times") != std::string::npos; }));
    CHECK(lines.front().find("script 'runaway'") == 0);
    // At most 8 messages a tick got through, and the game went on.
    CHECK(w.takeScriptMessages().size() == kMaxScriptMessagesPerTick * static_cast<std::size_t>(12.0f / kDt));
    CHECK(w.playing());
}

TEST_CASE("Scripts use the world's random numbers")
{
    const Map map = arena();
    Script s;
    s.var("roll", "int");
    const auto e = s.add("event.match_started");
    const auto r = s.add("math.random_int", {{"min", 0}, {"max", 1000000}});
    const auto set = s.add("var.set", {}, "roll");
    s.wire(e + ".then", set + ".exec");
    s.wire(r + ".result", set + ".value");
    const auto program = s.build();
    auto roll = [&] {
        World w(defs(), map, rules(GameMode::TeamDeathmatch));
        w.setScripts({program});
        tank(w, 0);
        tank(w, 1);
        idle(w, 3);
        return intVar(w, "roll");
    };
    const int a = roll();
    CHECK(a == roll());
    CHECK(a != 0);
}

TEST_CASE("The stock rules are the mode's script")
{
    for (int mode = 0; mode < kGameModeCount; ++mode)
        REQUIRE(defs().modeScripts[static_cast<std::size_t>(mode)]);
    CHECK(defs().modeScripts[static_cast<std::size_t>(GameMode::CaptureTheFlag)]->name == "Capture the flag");

    // Red shoots blue until blue is destroyed; returns red's kills and red's team score.
    auto duel = [](World& w) {
        const std::uint32_t red = tank(w, 0);
        const std::uint32_t blue = tank(w, 1);
        for (int i = 0; i < 1200 && w.findTank(blue)->deaths == 0 && w.findTank(blue)->alive; ++i) {
            w.setTankState(red, {0, 0, 0}, 0.0f);
            w.setTankState(blue, {0, 0, 12}, 0.0f);
            TankInput fire;
            fire.fire = true;
            w.setInput(red, fire);
            w.step(kDt);
        }
        w.setInput(red, {});
        idle(w, 1);
        return std::pair{w.findTank(red)->kills, w.match().teamScores[0]};
    };

    // Every World runs its mode's rules from the start, under any scripts it is given.
    World scored(defs(), arena(), rules(GameMode::TeamDeathmatch));
    REQUIRE(scored.scriptRuntime());
    CHECK(scored.scriptRuntime()->layers() == 1);
    CHECK(duel(scored) == std::pair{1, 1});

    // Without them (client prediction), nothing scores and nobody wins.
    WorldRules bare = rules(GameMode::TeamDeathmatch);
    bare.modeScript = false;
    World unscored(defs(), arena(), bare);
    CHECK_FALSE(unscored.scriptRuntime());
    CHECK(duel(unscored) == std::pair{0, 0});

    // The clock running out: the leading team wins, a level score is a draw.
    World timed(defs(), arena(), rules(GameMode::TeamDeathmatch, 1.0f));
    timed.setScripts({});
    tank(timed, 0);
    tank(timed, 1);
    timed.setTeamScore(1, 2);
    idle(timed, 70);
    CHECK_FALSE(timed.playing());
    CHECK(timed.match().winnerTeam == 1);
    World level(defs(), arena(), rules(GameMode::CaptureTheFlag, 60.0f));
    tank(level, 0);
    tank(level, 1);
    idle(level, 1);
    level.endMatchNow();
    CHECK_FALSE(level.playing());
    CHECK(level.match().winnerTeam == -1);
}

// The room's map and override scripts, as a server loads them.
std::vector<std::shared_ptr<const script::Program>> roomScripts(const Map& map, const std::string& mapName,
                                                                const std::vector<std::string>& overrides)
{
    const auto dir = findDataDir();
    REQUIRE(dir);
    std::string error;
    auto scripts = loadRoomScripts(*dir, map, mapName, overrides, &error);
    REQUIRE_MESSAGE(scripts, error);
    return programsOf(*scripts);
}

bool said(const std::vector<ScriptMessage>& messages, std::string_view text)
{
    return std::any_of(messages.begin(), messages.end(),
                       [&](const ScriptMessage& m) { return m.text.find(text) != std::string::npos; });
}

TEST_CASE("Shipped scripts: Gatehouse's hill, kill points, sudden death")
{
    SUBCASE("King of the hill on Gatehouse")
    {
        const auto dir = findDataDir();
        REQUIRE(dir);
        std::string error;
        const auto compiled = compileMapFile(*dir / "maps" / "gatehouse.json", &error);
        REQUIRE_MESSAGE(compiled, error);
        World w(defs(), compiled->map, rules(GameMode::FreeForAll));
        const auto scripts = roomScripts(compiled->map, "gatehouse", {});
        REQUIRE(scripts.size() == 1);
        CHECK(scripts[0]->name == "King of the hill");
        w.setScripts(scripts);
        const std::uint32_t top = tank(w, 0);
        const std::uint32_t below = tank(w, 0);
        idle(w, 1);
        w.setTankState(top, {0.0f, 6.3f, 0.0f}, 0.0f);
        w.setTankState(below, {-50.0f, 0.0f, -40.0f}, 0.0f);
        std::vector<ScriptMessage> messages;
        for (int i = 0; i < static_cast<int>(5.5f / kDt); ++i) {
            w.step(kDt);
            for (ScriptMessage& m : w.takeScriptMessages())
                messages.push_back(std::move(m));
        }
        CHECK(w.findTank(top)->position.y > 6.0f);
        CHECK(w.findTank(top)->score == 1);
        CHECK(w.findTank(below)->score == 0);
        CHECK(said(messages, "You are on the hill"));
        CHECK(said(messages, "Holding the hill: +1"));
        CHECK(w.scriptErrorCount() == 0);
    }

    SUBCASE("The Juggernaut on Crossroads")
    {
        World w(defs(), arena(), rules(GameMode::FreeForAll));
        const auto scripts = roomScripts(arena(), "crossroads", {});
        REQUIRE(scripts.size() == 1);
        CHECK(scripts[0]->name == "Juggernaut");
        w.setScripts(scripts);
        const std::uint32_t a = tank(w, 0);
        const std::uint32_t b = tank(w, 0);
        const std::uint32_t c = tank(w, 0);
        const auto awayAndAlive = [&](std::uint32_t id, glm::vec3 at) {
            for (int i = 0; i < 1200 && !w.findTank(id)->alive; ++i)
                w.step(kDt);
            REQUIRE(w.findTank(id)->alive);
            w.setTankState(id, at, 0.0f);
        };
        const auto messagesSince = [&] { return w.takeScriptMessages(); };

        // The first kill crowns the killer, with a bonus point (1 for the kill, 1 more).
        awayAndAlive(c, {40, 0, 40});
        REQUIRE(shoot(w, a, b));
        auto said1 = messagesSince();
        CHECK(said(said1, "is the Juggernaut"));
        CHECK(w.findTank(a)->score == 2);

        // The Juggernaut's own kills score as usual and crown nobody.
        awayAndAlive(b, {-40, 0, -40});
        REQUIRE(shoot(w, a, c));
        CHECK_FALSE(said(messagesSince(), "is the Juggernaut"));
        CHECK(w.findTank(a)->score == 3);

        // Destroying the Juggernaut takes the crown, and the bonus.
        awayAndAlive(c, {40, 0, 40});
        REQUIRE(shoot(w, c, a));
        CHECK(said(messagesSince(), "is the Juggernaut"));
        CHECK(w.findTank(c)->score == 2);
        CHECK(w.findTank(a)->score == 3);

        // Anyone else's kills are just kills.
        awayAndAlive(a, {-40, 0, 40});
        REQUIRE(shoot(w, b, a));
        CHECK_FALSE(said(messagesSince(), "is the Juggernaut"));
        CHECK(w.findTank(b)->score == 1);
        CHECK(w.scriptErrorCount() == 0);
    }

    SUBCASE("Kill points: an enemy kill is worth 2, for the team too")
    {
        World w(defs(), arena(), rules(GameMode::TeamDeathmatch));
        w.setScripts(roomScripts(arena(), "arena", {"examples/kill_points"}));
        const std::uint32_t red = tank(w, 0);
        const std::uint32_t blue = tank(w, 1);
        for (int i = 0; i < 1200 && w.findTank(blue)->deaths == 0; ++i) {
            w.setTankState(red, {0, 0, 0}, 0.0f);
            w.setTankState(blue, {0, 0, 12}, 0.0f);
            TankInput fire;
            fire.fire = true;
            w.setInput(red, fire);
            w.step(kDt);
        }
        CHECK(w.findTank(red)->kills == 1);
        CHECK(w.findTank(red)->score == 2);
        CHECK(w.match().teamScores[0] == 2);
    }

    SUBCASE("Sudden death: a level match plays on until someone leads")
    {
        World w(defs(), arena(), rules(GameMode::TeamDeathmatch, 1.0f));
        w.setScripts(roomScripts(arena(), "arena", {"examples/sudden_death"}));
        tank(w, 0);
        tank(w, 1);
        std::vector<ScriptMessage> messages;
        for (int i = 0; i < 180; ++i) {
            w.step(kDt);
            for (ScriptMessage& m : w.takeScriptMessages())
                messages.push_back(std::move(m));
        }
        CHECK(w.playing());
        CHECK(std::count_if(messages.begin(), messages.end(),
                            [](const ScriptMessage& m) { return m.text.find("Sudden death") != std::string::npos; }) ==
              1);
        w.setTeamScore(1, 1);
        idle(w, 2);
        CHECK_FALSE(w.playing());
        CHECK(w.match().winnerTeam == 1);

        // A match with a leader at the limit ends as usual.
        World led(defs(), arena(), rules(GameMode::TeamDeathmatch, 1.0f));
        led.setScripts(roomScripts(arena(), "arena", {"examples/sudden_death"}));
        tank(led, 0);
        tank(led, 1);
        led.setTeamScore(0, 2);
        idle(led, 70);
        CHECK_FALSE(led.playing());
        CHECK(led.match().winnerTeam == 0);
        CHECK(w.scriptErrorCount() == 0);
    }
}

TEST_CASE("The lobby harms nobody and never ends")
{
    World w(defs(), arena(), rules(GameMode::Lobby, 1.0f));
    CHECK(w.rules().mode == GameMode::Lobby);
    CHECK(w.rules().teams == 1);
    const std::uint32_t red = tank(w, 0);
    const std::uint32_t blue = tank(w, 0);
    bool hit = false;
    for (int i = 0; i < 600; ++i) {
        w.setTankState(red, {0, 0, 0}, 0.0f);
        w.setTankState(blue, {0, 0, 12}, 0.0f);
        TankInput fire;
        fire.fire = true;
        w.setInput(red, fire);
        w.step(kDt);
        for (const SimEvent& e : w.events())
            hit = hit || (e.type == SimEvent::Type::ProjectileHit || e.type == SimEvent::Type::TankDamaged);
    }
    CHECK(w.findTank(blue)->hitPoints == doctest::Approx(w.findTank(blue)->stats.maxHitPoints));
    CHECK(hit); // shots landed
    CHECK(w.findTank(blue)->deaths == 0);
    CHECK(w.findTank(red)->score == 0);
    CHECK(w.playing()); // ten seconds past its "time limit": the lobby's script never ends a match
}

TEST_CASE("Room scripts load in layers")
{
    const auto dir = findDataDir();
    REQUIRE(dir);
    const Map map = arena();
    std::string error;
    auto none = loadRoomScripts(*dir, map, "arena", {}, &error);
    REQUIRE_MESSAGE(none, error);
    const auto stock = none->size(); // the arena has no map script

    auto withOverride =
        loadRoomScripts(*dir, map, "arena", {"examples/kill_streak"}, &error);
    REQUIRE_MESSAGE(withOverride, error);
    REQUIRE(withOverride->size() == stock + 1);
    CHECK(withOverride->back().layer == RoomScript::Layer::Override);
    CHECK(withOverride->back().name == "Kill streak");
    CHECK(withOverride->back().file.stem() == "kill_streak");
    CHECK(withOverride->back().program);

    CHECK_FALSE(loadRoomScripts(*dir, map, "arena", {"examples/nope"}, &error));
    CHECK(error.find("no script") != std::string::npos);
    CHECK_FALSE(loadRoomScripts(*dir, map, "arena", {"../defs/modes"}, &error));
    CHECK(error.find("not a script name") != std::string::npos);
}

TEST_CASE("Script messages reach the right players")
{
    const auto dir = findDataDir();
    REQUIRE(dir);
    std::string error;
    auto compiled = compileMapFile(*dir / "maps" / "proving_ground.json", &error);
    REQUIRE_MESSAGE(compiled, error);
    const auto hash = game::hashGameContent(*dir, sim::Defs{}, *compiled);
    REQUIRE(hash);

    // Welcome each player by name, tell their team, and greet everyone at the start.
    Script s;
    const auto joined = s.add("event.player_joined");
    const auto seq = s.add("flow.sequence");
    s.wire(joined + ".then", seq + ".exec");
    const auto name = s.add("tank.name");
    s.wire(joined + ".tank", name + ".tank");
    const auto text = s.add("text.join", {{"a", "welcome "}});
    s.wire(name + ".result", text + ".b");
    const auto toTank = s.add("message.tank");
    s.wire(joined + ".tank", toTank + ".tank");
    s.wire(text + ".result", toTank + ".text");
    s.wire(seq + ".then1", toTank + ".exec");
    const auto team = s.add("tank.team");
    s.wire(joined + ".tank", team + ".tank");
    const auto toTeam = s.add("message.team", {{"text", "a teammate joined"}});
    s.wire(team + ".result", toTeam + ".team");
    s.wire(seq + ".then2", toTeam + ".exec");
    const auto start = s.add("event.match_started");
    const auto toAll = s.add("message.all", {{"text", "fight!"}});
    s.wire(start + ".then", toAll + ".exec");

    game::RoomConfig config{"proving_ground", *hash};
    config.scripts = {s.build("greeter")};
    game::ServerRoom room(defs(), compiled->map, config);
    std::map<std::uint32_t, std::vector<std::string>> received;
    auto pump = [&] {
        for (const auto& packet : room.takeOutgoing())
            if (net::peekType(packet.bytes) == net::MessageType::HudMessage) {
                const auto m = net::decodeHudMessage(packet.bytes);
                REQUIRE(m);
                CHECK(packet.reliable);
                received[packet.clientId].push_back(m->text);
            }
    };
    auto join = [&](std::uint32_t id, const std::string& player) {
        room.onConnect(id);
        net::Hello hello;
        hello.protocolVersion = net::kProtocolVersion;
        hello.playerName = player;
        hello.loadout = game::toWire(defs().defaultLoadout("medium"));
        room.onPacket(id, net::encode(hello));
        room.onPacket(id, net::encode(net::Ready{}));
    };
    join(1, "Ann");
    join(2, "Bo");
    room.addBot("medium"); // greeted too, but has no screen
    room.tick();
    pump();
    // Ann is red, Bo blue, the bot red.
    CHECK(received[1] == std::vector<std::string>{"fight!", "welcome Ann", "a teammate joined", "a teammate joined"});
    CHECK(received[2] == std::vector<std::string>{"fight!", "welcome Bo", "a teammate joined"});
    room.tick();
    pump();
    CHECK(received[1].size() == 4);

    // The client side keeps them for the game to show.
    net::Hello hello;
    hello.protocolVersion = net::kProtocolVersion;
    game::ClientSession session(defs(), hello);
    session.onPacket(net::encode(net::HudMessage{"hello there"}));
    CHECK(session.takeHudMessages() == std::vector<std::string>{"hello there"});
    CHECK(session.takeHudMessages().empty());
    // Too long or damaged packets are refused.
    CHECK_FALSE(net::decodeHudMessage(net::encode(net::Ready{})));
    auto truncated = net::encode(net::HudMessage{"abc"});
    truncated.pop_back();
    CHECK_FALSE(net::decodeHudMessage(truncated));
    CHECK(net::decodeHudMessage(net::encode(net::HudMessage{std::string(2000, 'x')}))->text.size() ==
          net::kMaxHudMessageLength);
}
