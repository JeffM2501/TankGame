#include "sim/WorldScripts.h"

#include "core/Log.h"
#include "script/Nodes.h"
#include "sim/SimConfig.h"

#include <glm/common.hpp>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace tg::sim
{

using script::Value;

namespace
{

constexpr const char* EVENT_TYPES[] = {
    "event.match_started",   "event.match_ended",      "event.time_limit",   "event.tick",
    "event.player_joined",   "event.player_left",      "event.tank_spawned", "event.tank_damaged",
    "event.tank_destroyed",  "event.pickup_collected", "event.flag_touched", "event.flag_base_touched",
    "event.trigger_entered", "event.trigger_left",
};
static_assert(std::size(EVENT_TYPES) == static_cast<std::size_t>(ScriptEvent::COUNT));

constexpr const char* HOOK_TYPES[] = {"hook.damage", "hook.allow_pickup", "hook.allow_loadout", "hook.allow_match_end"};
static_assert(std::size(HOOK_TYPES) == static_cast<std::size_t>(ScriptHook::COUNT));

constexpr std::size_t MAX_QUEUED_EVENTS = 10000; // per flush: events raising events raising events...
constexpr std::size_t MAX_LOG_LINES_PER_TICK = 16;
constexpr std::uint64_t REPEAT_TICKS = static_cast<std::uint64_t>(10 * TICK_RATE); // the same error, at most every 10 s

// What the game does for each query and action node.
enum class Op : std::uint8_t
{
    NONE,
    TANK_IS_VALID,
    TANK_ALIVE,
    TANK_TEAM,
    TANK_NAME,
    TANK_POSITION,
    TANK_HEALTH,
    TANK_SCORE,
    TANK_STAT,
    TANK_CARRIED_FLAG,
    TANK_IS_BOT,
    TANK_IS_ENEMY,
    TANK_IN_TRIGGER,
    TANKS_ALL,
    TANKS_ON_TEAM,
    TEAM_SCORE,
    TEAM_COUNT,
    TEAM_ALL,
    FLAG_OF_TEAM,
    FLAGS_ALL,
    FLAG_TEAM,
    FLAG_STATE,
    FLAG_POSITION,
    MATCH_CLOCK,
    MATCH_MODE,
    MATCH_PLAYING,
    MATCH_FRIENDLY_FIRE,
    ENTITY_POSITION,
    ENTITY_NAME,
    SCORE_ADD_TANK,
    SCORE_ADD_STAT,
    SCORE_ADD_TEAM,
    SCORE_SET_TEAM,
    MATCH_END,
    MESSAGE_TANK,
    MESSAGE_TEAM,
    MESSAGE_ALL,
    FLAG_ATTACH,
    FLAG_DROP,
    FLAG_SEND_HOME,
    FLAG_CAPTURED,
    MOVER_START,
    MOVER_STOP,
    PICKUP_SPAWN,
    TANK_HEAL,
    TANK_DAMAGE,
    TANK_DESTROY,
    TANK_GIVE_AMMO,
};

Op OpFor(const script::NodeDecl& decl)
{
    static const std::vector<Op> table = []
    {
        static const std::unordered_map<std::string, Op> byType{
            {"tank.is_valid", Op::TANK_IS_VALID},
            {"tank.alive", Op::TANK_ALIVE},
            {"tank.team", Op::TANK_TEAM},
            {"tank.name", Op::TANK_NAME},
            {"tank.position", Op::TANK_POSITION},
            {"tank.health", Op::TANK_HEALTH},
            {"tank.score", Op::TANK_SCORE},
            {"tank.stat", Op::TANK_STAT},
            {"tank.carried_flag", Op::TANK_CARRIED_FLAG},
            {"tank.is_bot", Op::TANK_IS_BOT},
            {"tank.is_enemy", Op::TANK_IS_ENEMY},
            {"tank.in_trigger", Op::TANK_IN_TRIGGER},
            {"tanks.all", Op::TANKS_ALL},
            {"tanks.on_team", Op::TANKS_ON_TEAM},
            {"team.score", Op::TEAM_SCORE},
            {"team.count", Op::TEAM_COUNT},
            {"team.all", Op::TEAM_ALL},
            {"flag.of_team", Op::FLAG_OF_TEAM},
            {"flags.all", Op::FLAGS_ALL},
            {"flag.team", Op::FLAG_TEAM},
            {"flag.state", Op::FLAG_STATE},
            {"flag.position", Op::FLAG_POSITION},
            {"match.clock", Op::MATCH_CLOCK},
            {"match.mode", Op::MATCH_MODE},
            {"match.playing", Op::MATCH_PLAYING},
            {"match.friendly_fire", Op::MATCH_FRIENDLY_FIRE},
            {"entity.position", Op::ENTITY_POSITION},
            {"entity.name", Op::ENTITY_NAME},
            {"score.add_tank", Op::SCORE_ADD_TANK},
            {"score.add_stat", Op::SCORE_ADD_STAT},
            {"score.add_team", Op::SCORE_ADD_TEAM},
            {"score.set_team", Op::SCORE_SET_TEAM},
            {"match.end", Op::MATCH_END},
            {"message.tank", Op::MESSAGE_TANK},
            {"message.team", Op::MESSAGE_TEAM},
            {"message.all", Op::MESSAGE_ALL},
            {"flag.attach", Op::FLAG_ATTACH},
            {"flag.drop", Op::FLAG_DROP},
            {"flag.send_home", Op::FLAG_SEND_HOME},
            {"flag.captured", Op::FLAG_CAPTURED},
            {"mover.start", Op::MOVER_START},
            {"mover.stop", Op::MOVER_STOP},
            {"pickup.spawn", Op::PICKUP_SPAWN},
            {"tank.heal", Op::TANK_HEAL},
            {"tank.damage", Op::TANK_DAMAGE},
            {"tank.destroy", Op::TANK_DESTROY},
            {"tank.give_ammo", Op::TANK_GIVE_AMMO},
        };
        std::vector<Op> ops;
        for (const script::NodeDecl& d : script::NodeRegistry())
        {
            const auto it = byType.find(d.type);
            ops.push_back(it == byType.end() ? Op::NONE : it->second);
        }
        return ops;
    }();
    const auto& registry = script::NodeRegistry();
    const auto index = static_cast<std::size_t>(&decl - registry.data());
    return index < table.size() ? table[index] : Op::NONE;
}

int* StatOf(Tank& t, const std::string& stat)
{
    if (stat == "kills")
    {
        return &t.kills;
    }
    if (stat == "deaths")
    {
        return &t.deaths;
    }
    if (stat == "captures")
    {
        return &t.captures;
    }
    return nullptr;
}

float Finite(float x, float fallback = 0.0f)
{
    return std::isfinite(x) ? x : fallback;
}

std::string Cut(const std::string& text, std::size_t limit)
{
    if (text.size() <= limit)
    {
        return text;
    }
    std::size_t end = limit;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80)
    {
        --end; // don't split a UTF-8 character
    }
    return text.substr(0, end);
}

} // namespace

const char* ScriptEventType(ScriptEvent event)
{
    return EVENT_TYPES[static_cast<std::size_t>(event)];
}

const char* ScriptHookType(ScriptHook hook)
{
    return HOOK_TYPES[static_cast<std::size_t>(hook)];
}

const char* PickupKindName(PickupType type)
{
    return type == PickupType::ARMOR ? "armor" : "ammo";
}

WorldScripts::WorldScripts(World& world, std::vector<std::shared_ptr<const script::Program>> layers)
    : m_world(world), m_runtime(*this)
{
    for (auto& layer : layers)
    {
        if (layer)
        {
            m_runtime.Add(std::move(layer));
        }
    }
    for (std::size_t e = 0; e < m_wants.size(); ++e)
    {
        m_wants[e] = m_runtime.HandlesEvent(EVENT_TYPES[e]);
    }
    for (std::size_t h = 0; h < m_hooks.size(); ++h)
    {
        m_hooks[h] = m_runtime.HandlesHook(HOOK_TYPES[h]);
    }
    m_runtime.onError = [this](const script::ScriptError& e)
    {
        Error(e.script + "|" + e.node + "|" + e.message, e.Text());
    };
}

void WorldScripts::Emit(bool isError, const std::string& line)
{
    if (sink)
    {
        sink(isError, line);
    }
    else if (isError)
    {
        TG_WARN("{}", line);
    }
    else
    {
        TG_INFO("{}", line);
    }
}

void WorldScripts::Error(const std::string& key, const std::string& text)
{
    const std::uint64_t now = m_world.TickCount();
    auto [it, fresh] = m_seen.try_emplace(key);
    Seen& seen = it->second;
    if (!fresh && now - seen.lastTick < REPEAT_TICKS)
    {
        ++seen.heldBack;
        return;
    }
    std::string line = text;
    if (seen.heldBack > 0)
    {
        line += " (and " + std::to_string(seen.heldBack) + " more times)";
    }
    seen.lastTick = now;
    seen.heldBack = 0;
    Emit(true, line);
}

void WorldScripts::Log(const std::string& scriptName, const std::string& text)
{
    if (++m_logsThisTick > MAX_LOG_LINES_PER_TICK)
    {
        return;
    }
    Emit(false, "script '" + scriptName + "': " + Cut(text, 512));
}

void WorldScripts::BeginTick()
{
    m_runtime.BeginTick();
    m_messagesThisTick = 0;
    m_logsThisTick = 0;
}

bool WorldScripts::Held()
{
    if (!m_runtime.IsPaused())
    {
        return false;
    }
    script::Debugger* debugger = m_runtime.GetDebugger();
    if (!debugger || debugger->ShouldResume())
    {
        BeginTick();
        m_runtime.Resume();
    }
    return m_runtime.IsPaused();
}

void WorldScripts::Queue(ScriptEvent event, std::vector<Value> args)
{
    m_queue.emplace_back(event, std::move(args));
}

void WorldScripts::RaiseNow(ScriptEvent event, std::vector<Value> args)
{
    m_runtime.Raise(EVENT_TYPES[static_cast<std::size_t>(event)], args);
}

void WorldScripts::Flush()
{
    if (m_flushing || m_runtime.IsPaused()) // paused: the queue waits
    {
        return;
    }
    m_flushing = true;
    std::size_t handled = 0;
    for (;;)
    {
        ApplyPendingEnd(); // may queue event.match_ended
        if (m_queue.empty())
        {
            break;
        }
        if (++handled > MAX_QUEUED_EVENTS)
        {
            ++m_ownErrors;
            Error("|events", "scripts raised more than " + std::to_string(MAX_QUEUED_EVENTS) +
                                 " events in one go (events causing events?); the rest are dropped");
            m_queue.clear();
            break;
        }
        auto [event, args] = std::move(m_queue.front());
        m_queue.pop_front();
        m_runtime.Raise(EVENT_TYPES[static_cast<std::size_t>(event)], args);
        if (m_runtime.IsPaused())
        {
            break;
        }
    }
    m_flushing = false;
}

void WorldScripts::ApplyPendingEnd()
{
    if (!m_pendingEnd)
    {
        return;
    }
    const auto [team, tankId] = *m_pendingEnd;
    m_pendingEnd.reset();
    if (!m_world.Playing())
    {
        return;
    }
    const int winnerTeam = m_world.m_rules.teams > 1 && ValidTeam(team) ? team : -1;
    const std::uint32_t winnerTank = m_world.m_rules.teams <= 1 && m_world.FindTank(tankId) ? tankId : 0;
    if (Hooks(ScriptHook::ALLOW_MATCH_END))
    {
        const WorldRules& rules = m_world.m_rules;
        const bool timeUp = rules.timeLimit > 0.0f && m_world.m_match.elapsed >= rules.timeLimit;
        if (!m_runtime.Hook(HOOK_TYPES[3], {Value::Team(winnerTeam), Value::Tank(winnerTank), Value::Boolean(timeUp)})
                 .AsBool())
        {
            return; // plays on
        }
    }
    m_world.m_match.winnerTeam = winnerTeam;
    m_world.m_match.winnerTank = winnerTank;
    m_world.EndMatch();
}

float WorldScripts::Damage(std::uint32_t victim, std::uint32_t attacker, float amount)
{
    if (!Hooks(ScriptHook::DAMAGE))
    {
        return amount;
    }
    const Value v = m_runtime.Hook(HOOK_TYPES[0], {Value::Tank(victim), Value::Tank(attacker), Value::Number(amount)});
    return std::clamp(Finite(v.f, amount), 0.0f, 1e9f);
}

bool WorldScripts::AllowPickup(std::uint32_t tankId, PickupType type)
{
    if (!Hooks(ScriptHook::ALLOW_PICKUP))
    {
        return true;
    }
    return m_runtime.Hook(HOOK_TYPES[1], {Value::Tank(tankId), Value::Text(PickupKindName(type))}).AsBool();
}

bool WorldScripts::AllowLoadout(std::uint32_t tankId)
{
    if (!Hooks(ScriptHook::ALLOW_LOADOUT))
    {
        return true;
    }
    return m_runtime.Hook(HOOK_TYPES[2], {Value::Tank(tankId)}).AsBool();
}

Value WorldScripts::HookDefault(std::string_view hook, const std::vector<Value>& args)
{
    if (hook == HOOK_TYPES[0])
    {
        return args.size() > 2 ? args[2] : Value::Number(0.0f);
    }
    return Value::Boolean(true);
}

std::uint32_t WorldScripts::Random()
{
    return m_world.NextRandom();
}

std::string WorldScripts::Describe(script::ValueType type, const Value& value)
{
    switch (type.base)
    {
    case script::BaseType::TANK:
    {
        const Tank* t = FindTank(value);
        return t ? (t->name.empty() ? "tank " + std::to_string(t->id) : t->name) : "nobody";
    }
    case script::BaseType::TEAM:
        return ValidTeam(value.i) ? TeamName(value.i) : "no team";
    case script::BaseType::FLAG:
    {
        const Flag* f = FindFlag(value);
        return f ? std::string(TeamName(f->team)) + " flag" : "no flag";
    }
    case script::BaseType::ENTITY:
    {
        const auto& entities = m_world.m_map.entities;
        if (value.i < 0 || static_cast<std::size_t>(value.i) >= entities.size())
        {
            return "no entity";
        }
        const std::string& name = entities[static_cast<std::size_t>(value.i)].name;
        return name.empty() ? "entity " + std::to_string(value.i) : name;
    }
    default:
        return Host::Describe(type, value);
    }
}

Tank* WorldScripts::FindTank(const Value& v) const
{
    return v.i == 0 ? nullptr : m_world.FindTankMutable(v.TankId());
}

Flag* WorldScripts::FindFlag(const Value& v) const
{
    auto& flags = m_world.m_flags;
    return v.i >= 0 && static_cast<std::size_t>(v.i) < flags.size() ? &flags[static_cast<std::size_t>(v.i)] : nullptr;
}

bool WorldScripts::ValidTeam(int team) const
{
    return m_world.m_rules.teams > 1 && team >= 0 && team < m_world.m_rules.teams;
}

void WorldScripts::Message(ScriptMessage::To to, std::uint32_t tankId, int team, const std::string& text)
{
    if (text.empty())
    {
        return;
    }
    if (++m_messagesThisTick > MAX_SCRIPT_MESSAGES_PER_TICK)
    {
        ++m_ownErrors;
        Error("|messages", "scripts showed more than " + std::to_string(MAX_SCRIPT_MESSAGES_PER_TICK) +
                               " messages in one tick; the rest are dropped");
        return;
    }
    m_world.m_scriptMessages.push_back({to, tankId, team, Cut(text, MAX_SCRIPT_MESSAGE_LENGTH)});
}

void WorldScripts::CallNode(const script::NodeDecl& node, const Value* in, Value* out, std::uint32_t given)
{
    World& w = m_world;
    const auto& flags = w.m_flags;
    auto flagIndexOfTeam = [&](int team)
    {
        for (std::size_t i = 0; i < flags.size(); ++i)
        {
            if (flags[i].team == team)
            {
                return static_cast<int>(i);
            }
        }
        return -1;
    };
    switch (OpFor(node))
    {
    case Op::NONE:
        return;

    // Tanks.
    case Op::TANK_IS_VALID:
        out[0] = Value::Boolean(FindTank(in[0]) != nullptr);
        return;
    case Op::TANK_ALIVE:
    {
        const Tank* t = FindTank(in[0]);
        out[0] = Value::Boolean(t && t->alive);
        return;
    }
    case Op::TANK_TEAM:
    {
        const Tank* t = FindTank(in[0]);
        out[0] = Value::Team(t && w.m_rules.teams > 1 ? t->team : -1);
        return;
    }
    case Op::TANK_NAME:
        out[0] = Value::Text(FindTank(in[0]) ? Describe({script::BaseType::TANK, false}, in[0]) : std::string());
        return;
    case Op::TANK_POSITION:
        if (const Tank* t = FindTank(in[0]))
        {
            out[0] = Value::Vector(t->position);
        }
        return;
    case Op::TANK_HEALTH:
        if (const Tank* t = FindTank(in[0]))
        {
            out[0] = Value::Number(t->hitPoints);
            out[1] = Value::Number(t->stats.maxHitPoints);
        }
        return;
    case Op::TANK_SCORE:
        if (const Tank* t = FindTank(in[0]))
        {
            out[0] = Value::Integer(t->score);
        }
        return;
    case Op::TANK_STAT:
        if (Tank* t = FindTank(in[0]))
        {
            if (const int* s = StatOf(*t, in[1].Str()))
            {
                out[0] = Value::Integer(*s);
            }
        }
        return;
    case Op::TANK_CARRIED_FLAG:
    {
        int index = -1;
        if (const Tank* t = FindTank(in[0]))
        {
            for (std::size_t i = 0; i < flags.size(); ++i)
            {
                if (flags[i].state == Flag::State::CARRIED && flags[i].carrier == t->id)
                {
                    index = static_cast<int>(i);
                }
            }
        }
        out[0] = Value::Flag(index);
        out[1] = Value::Boolean(index >= 0);
        return;
    }
    case Op::TANK_IS_BOT:
    {
        const Tank* t = FindTank(in[0]);
        out[0] = Value::Boolean(t && t->bot);
        return;
    }
    case Op::TANK_IS_ENEMY:
    {
        const Tank* a = FindTank(in[0]);
        const Tank* b = FindTank(in[1]);
        out[0] = Value::Boolean(a && b && w.IsEnemy(a->team, a->id, b->team, b->id));
        return;
    }
    case Op::TANK_IN_TRIGGER:
    {
        bool inside = false;
        if (const Tank* t = FindTank(in[0]))
        {
            for (const TriggerZone& z : w.m_triggers)
            {
                if (static_cast<int>(z.entityIndex) == in[1].i)
                {
                    inside = inside || std::binary_search(z.inside.begin(), z.inside.end(), t->id);
                }
            }
        }
        out[0] = Value::Boolean(inside);
        return;
    }
    case Op::TANKS_ALL:
    case Op::TANKS_ON_TEAM:
    {
        const bool all = OpFor(node) == Op::TANKS_ALL;
        std::vector<Value> list;
        for (const Tank& t : w.m_tanks)
        {
            if (all || (w.m_rules.teams > 1 && t.team == in[0].i))
            {
                list.push_back(Value::Tank(t.id));
            }
        }
        out[0] = Value::Items(std::move(list));
        return;
    }

    // Teams.
    case Op::TEAM_SCORE:
        if (ValidTeam(in[0].i))
        {
            out[0] = Value::Integer(w.m_match.teamScores[static_cast<std::size_t>(in[0].i)]);
        }
        return;
    case Op::TEAM_COUNT:
        out[0] = Value::Integer(w.m_rules.teams);
        return;
    case Op::TEAM_ALL:
    {
        std::vector<Value> list;
        if (w.m_rules.teams > 1)
        {
            for (int t = 0; t < w.m_rules.teams; ++t)
            {
                list.push_back(Value::Team(t));
            }
        }
        out[0] = Value::Items(std::move(list));
        return;
    }

    // Flags.
    case Op::FLAG_OF_TEAM:
        out[0] = Value::Flag(flagIndexOfTeam(in[0].i));
        return;
    case Op::FLAGS_ALL:
    {
        std::vector<Value> list;
        for (std::size_t i = 0; i < flags.size(); ++i)
        {
            list.push_back(Value::Flag(static_cast<int>(i)));
        }
        out[0] = Value::Items(std::move(list));
        return;
    }
    case Op::FLAG_TEAM:
    {
        const Flag* f = FindFlag(in[0]);
        out[0] = Value::Team(f ? f->team : -1);
        return;
    }
    case Op::FLAG_STATE:
        if (const Flag* f = FindFlag(in[0]))
        {
            out[0] = Value::Boolean(f->state == Flag::State::HOME);
            out[1] = Value::Boolean(f->state == Flag::State::CARRIED);
            out[2] = Value::Boolean(f->state == Flag::State::DROPPED);
            out[3] = Value::Tank(f->state == Flag::State::CARRIED ? f->carrier : 0);
            const auto index = static_cast<std::size_t>(f - flags.data());
            out[4] = Value::Number(f->state == Flag::State::DROPPED ? w.m_flagDroppedFor[index] : 0.0f);
        }
        return;
    case Op::FLAG_POSITION:
        if (const Flag* f = FindFlag(in[0]))
        {
            out[0] = Value::Vector(f->position);
            out[1] = Value::Vector(f->home);
        }
        return;

    // Match.
    case Op::MATCH_CLOCK:
        out[0] = Value::Number(w.m_match.elapsed);
        out[1] = Value::Number(w.m_rules.timeLimit);
        out[2] = Value::Integer(w.m_rules.scoreLimit);
        return;
    case Op::MATCH_MODE:
        out[0] = Value::Text(ModeId(w.m_rules.mode));
        return;
    case Op::MATCH_PLAYING:
        out[0] = Value::Boolean(w.Playing());
        return;
    case Op::MATCH_FRIENDLY_FIRE:
        out[0] = Value::Boolean(w.m_rules.friendlyFire);
        return;

    // Map entities.
    case Op::ENTITY_POSITION:
    {
        const auto& entities = w.m_map.entities;
        if (in[0].i < 0 || static_cast<std::size_t>(in[0].i) >= entities.size())
        {
            return;
        }
        const auto index = static_cast<std::size_t>(in[0].i);
        glm::vec3 p = entities[index].transform.position;
        if (const int m = w.MoverOfEntity(index); m >= 0)
        {
            const Mover& mover = w.m_movers[static_cast<std::size_t>(m)];
            p = mover.Apply(mover.PoseAt(static_cast<double>(w.m_tick)), p);
        }
        out[0] = Value::Vector(p);
        return;
    }
    case Op::ENTITY_NAME:
    {
        const auto& entities = w.m_map.entities;
        if (in[0].i >= 0 && static_cast<std::size_t>(in[0].i) < entities.size())
        {
            out[0] = Value::Text(entities[static_cast<std::size_t>(in[0].i)].name);
        }
        return;
    }

    // Score.
    case Op::SCORE_ADD_TANK:
        if (Tank* t = FindTank(in[0]))
        {
            t->score += in[1].i;
        }
        return;
    case Op::SCORE_ADD_STAT:
        if (Tank* t = FindTank(in[0]))
        {
            if (int* s = StatOf(*t, in[1].Str()))
            {
                *s += in[2].i;
            }
        }
        return;
    case Op::SCORE_ADD_TEAM:
        if (ValidTeam(in[0].i))
        {
            w.m_match.teamScores[static_cast<std::size_t>(in[0].i)] += in[1].i;
        }
        return;
    case Op::SCORE_SET_TEAM:
        if (ValidTeam(in[0].i))
        {
            w.m_match.teamScores[static_cast<std::size_t>(in[0].i)] = in[1].i;
        }
        return;
    case Op::MATCH_END:
        if (w.Playing())
        {
            m_pendingEnd = std::pair{in[0].i, in[1].TankId()};
        }
        return;

    // Messages.
    case Op::MESSAGE_TANK:
        if (const Tank* t = FindTank(in[0]))
        {
            Message(ScriptMessage::To::TANK, t->id, -1, in[1].Str());
        }
        return;
    case Op::MESSAGE_TEAM:
        if (ValidTeam(in[0].i))
        {
            Message(ScriptMessage::To::TEAM, 0, in[0].i, in[1].Str());
        }
        return;
    case Op::MESSAGE_ALL:
        Message(ScriptMessage::To::ALL, 0, -1, in[0].Str());
        return;

    // Flags.
    case Op::FLAG_ATTACH:
    {
        Flag* f = FindFlag(in[0]);
        Tank* t = FindTank(in[1]);
        if (!f || !t || !t->alive || !w.Playing())
        {
            return;
        }
        if (f->state == Flag::State::CARRIED && f->carrier == t->id)
        {
            return;
        }
        if (const Flag* other = w.CarriedFlag(t->id); other && other != f)
        {
            return; // one flag at a time
        }
        f->state = Flag::State::CARRIED;
        f->carrier = t->id;
        f->position = t->position;
        f->returnTimer = 0.0f;
        w.m_events.push_back(
            {SimEvent::Type::FLAG_TAKEN, t->id, 0, static_cast<std::size_t>(f->team), 0.0f, f->position});
        return;
    }
    case Op::FLAG_DROP:
    {
        Flag* f = FindFlag(in[0]);
        if (!f)
        {
            return;
        }
        const std::uint32_t carrier = f->state == Flag::State::CARRIED ? f->carrier : 0;
        const bool moved = (given & 2u) != 0;
        if (f->state == Flag::State::DROPPED && !moved)
        {
            return;
        }
        f->state = Flag::State::DROPPED;
        f->carrier = 0;
        if (moved)
        {
            f->position = glm::clamp(in[1].v, glm::vec3(-Map::MAX_COORDINATE), glm::vec3(Map::MAX_COORDINATE));
        }
        // The countdown players see; sending it home when it runs out is the script's job.
        f->returnTimer = (given & 4u) != 0 ? std::clamp(in[2].f, 0.0f, 3600.0f) : 0.0f;
        w.m_flagDroppedFor[static_cast<std::size_t>(f - flags.data())] = 0.0f;
        w.m_events.push_back(
            {SimEvent::Type::FLAG_DROPPED, carrier, 0, static_cast<std::size_t>(f->team), 0.0f, f->position});
        return;
    }
    case Op::FLAG_SEND_HOME:
        if (Flag* f = FindFlag(in[0]); f && f->state != Flag::State::HOME)
        {
            w.ReturnFlag(*f, in[1].TankId());
        }
        return;
    case Op::FLAG_CAPTURED:
    {
        Flag* f = FindFlag(in[0]);
        const Tank* by = FindTank(in[1]);
        if (!f || !by)
        {
            return;
        }
        const int own = flagIndexOfTeam(by->team);
        const glm::vec3 at = own >= 0 ? flags[static_cast<std::size_t>(own)].home : by->position;
        w.m_events.push_back({SimEvent::Type::FLAG_CAPTURED, by->id, static_cast<std::uint32_t>(std::max(0, by->team)),
                              static_cast<std::size_t>(f->team), 0.0f, at});
        f->state = Flag::State::HOME;
        f->position = f->home;
        f->carrier = 0;
        f->returnTimer = 0.0f;
        return;
    }

    // Map.
    case Op::MOVER_START:
    case Op::MOVER_STOP:
    {
        if (in[0].i < 0)
        {
            return;
        }
        const int m = w.MoverOfEntity(static_cast<std::size_t>(in[0].i));
        if (m < 0)
        {
            return;
        }
        Mover& mover = w.m_movers[static_cast<std::size_t>(m)];
        if (mover.mode != MoverMode::TRIGGERED)
        {
            return; // loops and ping-pongs always run
        }
        if (OpFor(node) == Op::MOVER_START)
        {
            w.StartMover(mover);
        }
        else
        {
            w.StopMover(mover);
        }
        return;
    }
    case Op::PICKUP_SPAWN:
    {
        const std::string& kind = in[0].Str();
        if (kind != "armor" && kind != "ammo")
        {
            return;
        }
        const glm::vec3 p = glm::clamp(in[1].v, glm::vec3(-Map::MAX_COORDINATE), glm::vec3(Map::MAX_COORDINATE));
        if (w.m_pickups.size() < 4096)
        {
            w.AddPickup(kind == "armor" ? PickupType::ARMOR : PickupType::AMMO, p, w.m_defs.pickups.dropLifetime, -1);
        }
        return;
    }

    // Tanks.
    case Op::TANK_HEAL:
        if (Tank* t = FindTank(in[0]); t && Finite(in[1].f) > 0.0f)
        {
            w.Heal(*t, in[1].f, 0);
        }
        return;
    case Op::TANK_DAMAGE:
        if (Tank* t = FindTank(in[0]); t && t->alive && w.Playing() && Finite(in[1].f) > 0.0f)
        {
            const Tank* attacker = FindTank(in[2]);
            w.ApplyDamage(*t, std::min(in[1].f, 1e9f), attacker ? attacker->id : 0, attacker ? attacker->team : -1,
                          attacker ? attacker->position : t->position);
        }
        return;
    case Op::TANK_DESTROY:
        if (Tank* t = FindTank(in[0]); t && t->alive && w.Playing())
        {
            const Tank* attacker = FindTank(in[1]);
            w.KillTank(*t, attacker ? attacker->id : 0);
        }
        return;
    case Op::TANK_GIVE_AMMO:
        if (Tank* t = FindTank(in[0]); t && t->alive && Finite(in[1].f) > 0.0f)
        {
            const float fraction = std::min(in[1].f, 1.0f);
            for (int slot = 0; slot < WEAPON_SLOTS; ++slot)
            {
                const int max = t->stats.maxAmmo[static_cast<std::size_t>(slot)];
                int& ammo = t->ammo[static_cast<std::size_t>(slot)];
                if (max > 0)
                {
                    ammo = std::min(max, ammo + std::max(1, static_cast<int>(std::ceil(max * fraction))));
                }
            }
        }
        return;
    }
}

} // namespace tg::sim
