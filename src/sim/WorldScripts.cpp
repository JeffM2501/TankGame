#include "sim/WorldScripts.h"

#include "core/Log.h"
#include "script/Nodes.h"
#include "sim/SimConfig.h"

#include <algorithm>
#include <cmath>
#include <glm/common.hpp>
#include <unordered_map>

namespace tg::sim {

using script::Value;

namespace {

constexpr const char* kEventTypes[] = {
    "event.match_started",   "event.match_ended",   "event.time_limit",      "event.tick",
    "event.player_joined",   "event.player_left",   "event.tank_spawned",    "event.tank_damaged",
    "event.tank_destroyed",  "event.pickup_collected", "event.flag_touched", "event.flag_base_touched",
    "event.trigger_entered", "event.trigger_left",
};
static_assert(std::size(kEventTypes) == static_cast<std::size_t>(ScriptEvent::Count));

constexpr const char* kHookTypes[] = {"hook.damage", "hook.allow_pickup", "hook.allow_loadout",
                                      "hook.allow_match_end"};
static_assert(std::size(kHookTypes) == static_cast<std::size_t>(ScriptHook::Count));

constexpr std::size_t kMaxQueuedEvents = 10000;  // per flush: events raising events raising events...
constexpr std::size_t kMaxLogLinesPerTick = 16;
constexpr std::uint64_t kRepeatTicks = static_cast<std::uint64_t>(10 * kTickRate); // the same error, at most every 10 s

// What the game does for each query and action node.
enum class Op : std::uint8_t {
    None,
    TankIsValid, TankAlive, TankTeam, TankName, TankPosition, TankHealth, TankScore, TankStat, TankCarriedFlag,
    TankIsBot, TankIsEnemy, TankInTrigger, TanksAll, TanksOnTeam,
    TeamScore, TeamCount, TeamAll,
    FlagOfTeam, FlagsAll, FlagTeam, FlagState, FlagPosition,
    MatchClock, MatchMode, MatchPlaying, MatchFriendlyFire,
    EntityPosition, EntityName,
    ScoreAddTank, ScoreAddStat, ScoreAddTeam, ScoreSetTeam, MatchEnd,
    MessageTank, MessageTeam, MessageAll,
    FlagAttach, FlagDrop, FlagSendHome, FlagCaptured,
    MoverStart, MoverStop, PickupSpawn,
    TankHeal, TankDamage, TankDestroy, TankGiveAmmo,
};

Op opFor(const script::NodeDecl& decl)
{
    static const std::vector<Op> table = [] {
        static const std::unordered_map<std::string, Op> byType{
            {"tank.is_valid", Op::TankIsValid},     {"tank.alive", Op::TankAlive},
            {"tank.team", Op::TankTeam},            {"tank.name", Op::TankName},
            {"tank.position", Op::TankPosition},    {"tank.health", Op::TankHealth},
            {"tank.score", Op::TankScore},          {"tank.stat", Op::TankStat},
            {"tank.carried_flag", Op::TankCarriedFlag}, {"tank.is_bot", Op::TankIsBot},
            {"tank.is_enemy", Op::TankIsEnemy},     {"tank.in_trigger", Op::TankInTrigger},
            {"tanks.all", Op::TanksAll},            {"tanks.on_team", Op::TanksOnTeam},
            {"team.score", Op::TeamScore},          {"team.count", Op::TeamCount},
            {"team.all", Op::TeamAll},              {"flag.of_team", Op::FlagOfTeam},
            {"flags.all", Op::FlagsAll},            {"flag.team", Op::FlagTeam},
            {"flag.state", Op::FlagState},          {"flag.position", Op::FlagPosition},
            {"match.clock", Op::MatchClock},        {"match.mode", Op::MatchMode},
            {"match.playing", Op::MatchPlaying},    {"match.friendly_fire", Op::MatchFriendlyFire},
            {"entity.position", Op::EntityPosition}, {"entity.name", Op::EntityName},
            {"score.add_tank", Op::ScoreAddTank},   {"score.add_stat", Op::ScoreAddStat},
            {"score.add_team", Op::ScoreAddTeam},   {"score.set_team", Op::ScoreSetTeam},
            {"match.end", Op::MatchEnd},            {"message.tank", Op::MessageTank},
            {"message.team", Op::MessageTeam},      {"message.all", Op::MessageAll},
            {"flag.attach", Op::FlagAttach},        {"flag.drop", Op::FlagDrop},
            {"flag.send_home", Op::FlagSendHome},   {"flag.captured", Op::FlagCaptured},
            {"mover.start", Op::MoverStart},        {"mover.stop", Op::MoverStop},
            {"pickup.spawn", Op::PickupSpawn},      {"tank.heal", Op::TankHeal},
            {"tank.damage", Op::TankDamage},        {"tank.destroy", Op::TankDestroy},
            {"tank.give_ammo", Op::TankGiveAmmo},
        };
        std::vector<Op> ops;
        for (const script::NodeDecl& d : script::nodeRegistry()) {
            const auto it = byType.find(d.type);
            ops.push_back(it == byType.end() ? Op::None : it->second);
        }
        return ops;
    }();
    const auto& registry = script::nodeRegistry();
    const auto index = static_cast<std::size_t>(&decl - registry.data());
    return index < table.size() ? table[index] : Op::None;
}

int* statOf(Tank& t, const std::string& stat)
{
    if (stat == "kills")
        return &t.kills;
    if (stat == "deaths")
        return &t.deaths;
    if (stat == "captures")
        return &t.captures;
    return nullptr;
}

float finite(float x, float fallback = 0.0f)
{
    return std::isfinite(x) ? x : fallback;
}

std::string cut(const std::string& text, std::size_t limit)
{
    if (text.size() <= limit)
        return text;
    std::size_t end = limit;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80)
        --end; // don't split a UTF-8 character
    return text.substr(0, end);
}

} // namespace

const char* scriptEventType(ScriptEvent event)
{
    return kEventTypes[static_cast<std::size_t>(event)];
}

const char* scriptHookType(ScriptHook hook)
{
    return kHookTypes[static_cast<std::size_t>(hook)];
}

const char* pickupKindName(PickupType type)
{
    return type == PickupType::Armor ? "armor" : "ammo";
}

WorldScripts::WorldScripts(World& world, std::vector<std::shared_ptr<const script::Program>> layers)
    : m_world(world), m_runtime(*this)
{
    for (auto& layer : layers)
        if (layer)
            m_runtime.add(std::move(layer));
    for (std::size_t e = 0; e < m_wants.size(); ++e)
        m_wants[e] = m_runtime.handlesEvent(kEventTypes[e]);
    for (std::size_t h = 0; h < m_hooks.size(); ++h)
        m_hooks[h] = m_runtime.handlesHook(kHookTypes[h]);
    m_runtime.onError = [this](const script::ScriptError& e) {
        error(e.script + "|" + e.node + "|" + e.message, e.text());
    };
}

void WorldScripts::emit(bool isError, const std::string& line)
{
    if (sink)
        sink(isError, line);
    else if (isError)
        TG_WARN("{}", line);
    else
        TG_INFO("{}", line);
}

void WorldScripts::error(const std::string& key, const std::string& text)
{
    const std::uint64_t now = m_world.tickCount();
    auto [it, fresh] = m_seen.try_emplace(key);
    Seen& seen = it->second;
    if (!fresh && now - seen.lastTick < kRepeatTicks) {
        ++seen.heldBack;
        return;
    }
    std::string line = text;
    if (seen.heldBack > 0)
        line += " (and " + std::to_string(seen.heldBack) + " more times)";
    seen.lastTick = now;
    seen.heldBack = 0;
    emit(true, line);
}

void WorldScripts::log(const std::string& scriptName, const std::string& text)
{
    if (++m_logsThisTick > kMaxLogLinesPerTick)
        return;
    emit(false, "script '" + scriptName + "': " + cut(text, 512));
}

void WorldScripts::beginTick()
{
    m_runtime.beginTick();
    m_messagesThisTick = 0;
    m_logsThisTick = 0;
}

bool WorldScripts::held()
{
    if (!m_runtime.paused())
        return false;
    script::Debugger* debugger = m_runtime.debugger();
    if (!debugger || debugger->shouldResume()) {
        beginTick();
        m_runtime.resume();
    }
    return m_runtime.paused();
}

void WorldScripts::queue(ScriptEvent event, std::vector<Value> args)
{
    m_queue.emplace_back(event, std::move(args));
}

void WorldScripts::raiseNow(ScriptEvent event, std::vector<Value> args)
{
    m_runtime.raise(kEventTypes[static_cast<std::size_t>(event)], args);
}

void WorldScripts::flush()
{
    if (m_flushing || m_runtime.paused()) // paused: the queue waits
        return;
    m_flushing = true;
    std::size_t handled = 0;
    for (;;) {
        applyPendingEnd(); // may queue event.match_ended
        if (m_queue.empty())
            break;
        if (++handled > kMaxQueuedEvents) {
            ++m_ownErrors;
            error("|events", "scripts raised more than " + std::to_string(kMaxQueuedEvents) +
                                 " events in one go (events causing events?); the rest are dropped");
            m_queue.clear();
            break;
        }
        auto [event, args] = std::move(m_queue.front());
        m_queue.pop_front();
        m_runtime.raise(kEventTypes[static_cast<std::size_t>(event)], args);
        if (m_runtime.paused())
            break;
    }
    m_flushing = false;
}

void WorldScripts::applyPendingEnd()
{
    if (!m_pendingEnd)
        return;
    const auto [team, tankId] = *m_pendingEnd;
    m_pendingEnd.reset();
    if (!m_world.playing())
        return;
    const int winnerTeam = m_world.m_rules.teams > 1 && validTeam(team) ? team : -1;
    const std::uint32_t winnerTank = m_world.m_rules.teams <= 1 && m_world.findTank(tankId) ? tankId : 0;
    if (hooks(ScriptHook::AllowMatchEnd)) {
        const WorldRules& rules = m_world.m_rules;
        const bool timeUp = rules.timeLimit > 0.0f && m_world.m_match.elapsed >= rules.timeLimit;
        if (!m_runtime.hook(kHookTypes[3], {Value::team(winnerTeam), Value::tank(winnerTank), Value::boolean(timeUp)})
                 .asBool())
            return; // plays on
    }
    m_world.m_match.winnerTeam = winnerTeam;
    m_world.m_match.winnerTank = winnerTank;
    m_world.endMatch();
}

float WorldScripts::damage(std::uint32_t victim, std::uint32_t attacker, float amount)
{
    if (!hooks(ScriptHook::Damage))
        return amount;
    const Value v = m_runtime.hook(kHookTypes[0], {Value::tank(victim), Value::tank(attacker), Value::number(amount)});
    return std::clamp(finite(v.f, amount), 0.0f, 1e9f);
}

bool WorldScripts::allowPickup(std::uint32_t tankId, PickupType type)
{
    if (!hooks(ScriptHook::AllowPickup))
        return true;
    return m_runtime.hook(kHookTypes[1], {Value::tank(tankId), Value::text(pickupKindName(type))}).asBool();
}

bool WorldScripts::allowLoadout(std::uint32_t tankId)
{
    if (!hooks(ScriptHook::AllowLoadout))
        return true;
    return m_runtime.hook(kHookTypes[2], {Value::tank(tankId)}).asBool();
}

Value WorldScripts::hookDefault(std::string_view hook, const std::vector<Value>& args)
{
    if (hook == kHookTypes[0])
        return args.size() > 2 ? args[2] : Value::number(0.0f);
    return Value::boolean(true);
}

std::uint32_t WorldScripts::random()
{
    return m_world.nextRandom();
}

std::string WorldScripts::describe(script::ValueType type, const Value& value)
{
    switch (type.base) {
    case script::BaseType::Tank: {
        const Tank* t = tank(value);
        return t ? (t->name.empty() ? "tank " + std::to_string(t->id) : t->name) : "nobody";
    }
    case script::BaseType::Team: return validTeam(value.i) ? teamName(value.i) : "no team";
    case script::BaseType::Flag: {
        const Flag* f = flag(value);
        return f ? std::string(teamName(f->team)) + " flag" : "no flag";
    }
    case script::BaseType::Entity: {
        const auto& entities = m_world.m_map.entities;
        if (value.i < 0 || static_cast<std::size_t>(value.i) >= entities.size())
            return "no entity";
        const std::string& name = entities[static_cast<std::size_t>(value.i)].name;
        return name.empty() ? "entity " + std::to_string(value.i) : name;
    }
    default: return Host::describe(type, value);
    }
}

Tank* WorldScripts::tank(const Value& v) const
{
    return v.i == 0 ? nullptr : m_world.findTankMutable(v.tankId());
}

Flag* WorldScripts::flag(const Value& v) const
{
    auto& flags = m_world.m_flags;
    return v.i >= 0 && static_cast<std::size_t>(v.i) < flags.size() ? &flags[static_cast<std::size_t>(v.i)] : nullptr;
}

bool WorldScripts::validTeam(int team) const
{
    return m_world.m_rules.teams > 1 && team >= 0 && team < m_world.m_rules.teams;
}

void WorldScripts::message(ScriptMessage::To to, std::uint32_t tankId, int team, const std::string& text)
{
    if (text.empty())
        return;
    if (++m_messagesThisTick > kMaxScriptMessagesPerTick) {
        ++m_ownErrors;
        error("|messages", "scripts showed more than " + std::to_string(kMaxScriptMessagesPerTick) +
                               " messages in one tick; the rest are dropped");
        return;
    }
    m_world.m_scriptMessages.push_back({to, tankId, team, cut(text, kMaxScriptMessageLength)});
}

void WorldScripts::call(const script::NodeDecl& node, const Value* in, Value* out, std::uint32_t given)
{
    World& w = m_world;
    const auto& flags = w.m_flags;
    auto flagIndexOfTeam = [&](int team) {
        for (std::size_t i = 0; i < flags.size(); ++i)
            if (flags[i].team == team)
                return static_cast<int>(i);
        return -1;
    };
    switch (opFor(node)) {
    case Op::None: return;

    // Tanks.
    case Op::TankIsValid: out[0] = Value::boolean(tank(in[0]) != nullptr); return;
    case Op::TankAlive: {
        const Tank* t = tank(in[0]);
        out[0] = Value::boolean(t && t->alive);
        return;
    }
    case Op::TankTeam: {
        const Tank* t = tank(in[0]);
        out[0] = Value::team(t && w.m_rules.teams > 1 ? t->team : -1);
        return;
    }
    case Op::TankName:
        out[0] = Value::text(tank(in[0]) ? describe({script::BaseType::Tank, false}, in[0]) : std::string());
        return;
    case Op::TankPosition:
        if (const Tank* t = tank(in[0]))
            out[0] = Value::vector(t->position);
        return;
    case Op::TankHealth:
        if (const Tank* t = tank(in[0])) {
            out[0] = Value::number(t->hitPoints);
            out[1] = Value::number(t->stats.maxHitPoints);
        }
        return;
    case Op::TankScore:
        if (const Tank* t = tank(in[0]))
            out[0] = Value::integer(t->score);
        return;
    case Op::TankStat:
        if (Tank* t = tank(in[0]))
            if (const int* s = statOf(*t, in[1].str()))
                out[0] = Value::integer(*s);
        return;
    case Op::TankCarriedFlag: {
        int index = -1;
        if (const Tank* t = tank(in[0]))
            for (std::size_t i = 0; i < flags.size(); ++i)
                if (flags[i].state == Flag::State::Carried && flags[i].carrier == t->id)
                    index = static_cast<int>(i);
        out[0] = Value::flag(index);
        out[1] = Value::boolean(index >= 0);
        return;
    }
    case Op::TankIsBot: {
        const Tank* t = tank(in[0]);
        out[0] = Value::boolean(t && t->bot);
        return;
    }
    case Op::TankIsEnemy: {
        const Tank* a = tank(in[0]);
        const Tank* b = tank(in[1]);
        out[0] = Value::boolean(a && b && w.isEnemy(a->team, a->id, b->team, b->id));
        return;
    }
    case Op::TankInTrigger: {
        bool inside = false;
        if (const Tank* t = tank(in[0]))
            for (const TriggerZone& z : w.m_triggers)
                if (static_cast<int>(z.entityIndex) == in[1].i)
                    inside = inside || std::binary_search(z.inside.begin(), z.inside.end(), t->id);
        out[0] = Value::boolean(inside);
        return;
    }
    case Op::TanksAll:
    case Op::TanksOnTeam: {
        const bool all = opFor(node) == Op::TanksAll;
        std::vector<Value> list;
        for (const Tank& t : w.m_tanks)
            if (all || (w.m_rules.teams > 1 && t.team == in[0].i))
                list.push_back(Value::tank(t.id));
        out[0] = Value::items(std::move(list));
        return;
    }

    // Teams.
    case Op::TeamScore:
        if (validTeam(in[0].i))
            out[0] = Value::integer(w.m_match.teamScores[static_cast<std::size_t>(in[0].i)]);
        return;
    case Op::TeamCount: out[0] = Value::integer(w.m_rules.teams); return;
    case Op::TeamAll: {
        std::vector<Value> list;
        if (w.m_rules.teams > 1)
            for (int t = 0; t < w.m_rules.teams; ++t)
                list.push_back(Value::team(t));
        out[0] = Value::items(std::move(list));
        return;
    }

    // Flags.
    case Op::FlagOfTeam: out[0] = Value::flag(flagIndexOfTeam(in[0].i)); return;
    case Op::FlagsAll: {
        std::vector<Value> list;
        for (std::size_t i = 0; i < flags.size(); ++i)
            list.push_back(Value::flag(static_cast<int>(i)));
        out[0] = Value::items(std::move(list));
        return;
    }
    case Op::FlagTeam: {
        const Flag* f = flag(in[0]);
        out[0] = Value::team(f ? f->team : -1);
        return;
    }
    case Op::FlagState:
        if (const Flag* f = flag(in[0])) {
            out[0] = Value::boolean(f->state == Flag::State::Home);
            out[1] = Value::boolean(f->state == Flag::State::Carried);
            out[2] = Value::boolean(f->state == Flag::State::Dropped);
            out[3] = Value::tank(f->state == Flag::State::Carried ? f->carrier : 0);
            const auto index = static_cast<std::size_t>(f - flags.data());
            out[4] = Value::number(f->state == Flag::State::Dropped ? w.m_flagDroppedFor[index] : 0.0f);
        }
        return;
    case Op::FlagPosition:
        if (const Flag* f = flag(in[0])) {
            out[0] = Value::vector(f->position);
            out[1] = Value::vector(f->home);
        }
        return;

    // Match.
    case Op::MatchClock:
        out[0] = Value::number(w.m_match.elapsed);
        out[1] = Value::number(w.m_rules.timeLimit);
        out[2] = Value::integer(w.m_rules.scoreLimit);
        return;
    case Op::MatchMode: out[0] = Value::text(modeId(w.m_rules.mode)); return;
    case Op::MatchPlaying: out[0] = Value::boolean(w.playing()); return;
    case Op::MatchFriendlyFire: out[0] = Value::boolean(w.m_rules.friendlyFire); return;

    // Map entities.
    case Op::EntityPosition: {
        const auto& entities = w.m_map.entities;
        if (in[0].i < 0 || static_cast<std::size_t>(in[0].i) >= entities.size())
            return;
        const auto index = static_cast<std::size_t>(in[0].i);
        glm::vec3 p = entities[index].transform.position;
        if (const int m = w.moverOfEntity(index); m >= 0) {
            const Mover& mover = w.m_movers[static_cast<std::size_t>(m)];
            p = mover.apply(mover.poseAt(static_cast<double>(w.m_tick)), p);
        }
        out[0] = Value::vector(p);
        return;
    }
    case Op::EntityName: {
        const auto& entities = w.m_map.entities;
        if (in[0].i >= 0 && static_cast<std::size_t>(in[0].i) < entities.size())
            out[0] = Value::text(entities[static_cast<std::size_t>(in[0].i)].name);
        return;
    }

    // Score.
    case Op::ScoreAddTank:
        if (Tank* t = tank(in[0]))
            t->score += in[1].i;
        return;
    case Op::ScoreAddStat:
        if (Tank* t = tank(in[0]))
            if (int* s = statOf(*t, in[1].str()))
                *s += in[2].i;
        return;
    case Op::ScoreAddTeam:
        if (validTeam(in[0].i))
            w.m_match.teamScores[static_cast<std::size_t>(in[0].i)] += in[1].i;
        return;
    case Op::ScoreSetTeam:
        if (validTeam(in[0].i))
            w.m_match.teamScores[static_cast<std::size_t>(in[0].i)] = in[1].i;
        return;
    case Op::MatchEnd:
        if (w.playing())
            m_pendingEnd = std::pair{in[0].i, in[1].tankId()};
        return;

    // Messages.
    case Op::MessageTank:
        if (const Tank* t = tank(in[0]))
            message(ScriptMessage::To::Tank, t->id, -1, in[1].str());
        return;
    case Op::MessageTeam:
        if (validTeam(in[0].i))
            message(ScriptMessage::To::Team, 0, in[0].i, in[1].str());
        return;
    case Op::MessageAll: message(ScriptMessage::To::All, 0, -1, in[0].str()); return;

    // Flags.
    case Op::FlagAttach: {
        Flag* f = flag(in[0]);
        Tank* t = tank(in[1]);
        if (!f || !t || !t->alive || !w.playing())
            return;
        if (f->state == Flag::State::Carried && f->carrier == t->id)
            return;
        if (const Flag* other = w.carriedFlag(t->id); other && other != f)
            return; // one flag at a time
        f->state = Flag::State::Carried;
        f->carrier = t->id;
        f->position = t->position;
        f->returnTimer = 0.0f;
        w.m_events.push_back(
            {SimEvent::Type::FlagTaken, t->id, 0, static_cast<std::size_t>(f->team), 0.0f, f->position});
        return;
    }
    case Op::FlagDrop: {
        Flag* f = flag(in[0]);
        if (!f)
            return;
        const std::uint32_t carrier = f->state == Flag::State::Carried ? f->carrier : 0;
        const bool moved = (given & 2u) != 0;
        if (f->state == Flag::State::Dropped && !moved)
            return;
        f->state = Flag::State::Dropped;
        f->carrier = 0;
        if (moved)
            f->position = glm::clamp(in[1].v, glm::vec3(-Map::kMaxCoordinate), glm::vec3(Map::kMaxCoordinate));
        // The countdown players see; sending it home when it runs out is the script's job.
        f->returnTimer = (given & 4u) != 0 ? std::clamp(in[2].f, 0.0f, 3600.0f) : 0.0f;
        w.m_flagDroppedFor[static_cast<std::size_t>(f - flags.data())] = 0.0f;
        w.m_events.push_back(
            {SimEvent::Type::FlagDropped, carrier, 0, static_cast<std::size_t>(f->team), 0.0f, f->position});
        return;
    }
    case Op::FlagSendHome:
        if (Flag* f = flag(in[0]); f && f->state != Flag::State::Home)
            w.returnFlag(*f, in[1].tankId());
        return;
    case Op::FlagCaptured: {
        Flag* f = flag(in[0]);
        const Tank* by = tank(in[1]);
        if (!f || !by)
            return;
        const int own = flagIndexOfTeam(by->team);
        const glm::vec3 at = own >= 0 ? flags[static_cast<std::size_t>(own)].home : by->position;
        w.m_events.push_back({SimEvent::Type::FlagCaptured, by->id, static_cast<std::uint32_t>(std::max(0, by->team)),
                              static_cast<std::size_t>(f->team), 0.0f, at});
        f->state = Flag::State::Home;
        f->position = f->home;
        f->carrier = 0;
        f->returnTimer = 0.0f;
        return;
    }

    // Map.
    case Op::MoverStart:
    case Op::MoverStop: {
        if (in[0].i < 0)
            return;
        const int m = w.moverOfEntity(static_cast<std::size_t>(in[0].i));
        if (m < 0)
            return;
        Mover& mover = w.m_movers[static_cast<std::size_t>(m)];
        if (mover.mode != MoverMode::Triggered)
            return; // loops and ping-pongs always run
        if (opFor(node) == Op::MoverStart)
            w.startMover(mover);
        else
            w.stopMover(mover);
        return;
    }
    case Op::PickupSpawn: {
        const std::string& kind = in[0].str();
        if (kind != "armor" && kind != "ammo")
            return;
        const glm::vec3 p = glm::clamp(in[1].v, glm::vec3(-Map::kMaxCoordinate), glm::vec3(Map::kMaxCoordinate));
        if (w.m_pickups.size() < 4096)
            w.addPickup(kind == "armor" ? PickupType::Armor : PickupType::Ammo, p, w.m_defs.pickups.dropLifetime, -1);
        return;
    }

    // Tanks.
    case Op::TankHeal:
        if (Tank* t = tank(in[0]); t && finite(in[1].f) > 0.0f)
            w.heal(*t, in[1].f, 0);
        return;
    case Op::TankDamage:
        if (Tank* t = tank(in[0]); t && t->alive && w.playing() && finite(in[1].f) > 0.0f) {
            const Tank* attacker = tank(in[2]);
            w.applyDamage(*t, std::min(in[1].f, 1e9f), attacker ? attacker->id : 0, attacker ? attacker->team : -1,
                          attacker ? attacker->position : t->position);
        }
        return;
    case Op::TankDestroy:
        if (Tank* t = tank(in[0]); t && t->alive && w.playing()) {
            const Tank* attacker = tank(in[1]);
            w.killTank(*t, attacker ? attacker->id : 0);
        }
        return;
    case Op::TankGiveAmmo:
        if (Tank* t = tank(in[0]); t && t->alive && finite(in[1].f) > 0.0f) {
            const float fraction = std::min(in[1].f, 1.0f);
            for (int slot = 0; slot < kWeaponSlots; ++slot) {
                const int max = t->stats.maxAmmo[static_cast<std::size_t>(slot)];
                int& ammo = t->ammo[static_cast<std::size_t>(slot)];
                if (max > 0)
                    ammo = std::min(max, ammo + std::max(1, static_cast<int>(std::ceil(max * fraction))));
            }
        }
        return;
    }
}

} // namespace tg::sim
