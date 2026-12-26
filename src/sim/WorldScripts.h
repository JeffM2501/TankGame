#pragma once

// The bridge between a World and its scripts: the game side of the script
// host (every query and action node), the events and hooks the World raises,
// and script logging. World owns one when scripts are set (World::SetScripts).
//
// Events are queued as the step goes and run at safe points (flush), where no
// loop over tanks, shots or pickups is in progress; hooks are asked on the
// spot, so actions that could disturb a loop (ending the match) wait for the
// next flush.

#include "script/Runtime.h"
#include "sim/World.h"

#include <deque>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tg::sim
{

enum class ScriptEvent : std::uint8_t
{
    MATCH_STARTED,
    MATCH_ENDED, // winner team, winner tank
    TIME_LIMIT,
    TICK,              // dt
    PLAYER_JOINED,     // tank
    PLAYER_LEFT,       // tank
    TANK_SPAWNED,      // tank
    TANK_DAMAGED,      // victim, attacker, amount
    TANK_DESTROYED,    // victim, killer
    PICKUP_COLLECTED,  // tank, kind
    FLAG_TOUCHED,      // tank, flag
    FLAG_BASE_TOUCHED, // tank, team
    TRIGGER_ENTERED,   // tank, trigger entity
    TRIGGER_LEFT,      // tank, trigger entity
    COUNT,
};

enum class ScriptHook : std::uint8_t
{
    DAMAGE,
    ALLOW_PICKUP,
    ALLOW_LOADOUT,
    ALLOW_MATCH_END,
    COUNT
};

[[nodiscard]] const char* ScriptEventType(ScriptEvent event); // "event.tick"...
[[nodiscard]] const char* ScriptHookType(ScriptHook hook);    // "hook.damage"...
[[nodiscard]] const char* PickupKindName(PickupType type);    // "armor", "ammo"

class WorldScripts final : public script::Host
{
public:
    WorldScripts(World& world, std::vector<std::shared_ptr<const script::Program>> layers);

    [[nodiscard]] bool Wants(ScriptEvent event) const
    {
        return m_wants[static_cast<std::size_t>(event)];
    }
    [[nodiscard]] bool Hooks(ScriptHook hook) const
    {
        return m_hooks[static_cast<std::size_t>(hook)];
    }

    // Queues an event for the next flush (only call when wants(event)).
    void Queue(ScriptEvent event, std::vector<script::Value> args);
    // Runs queued events (and what they queue in turn), then a pending match end.
    void Flush();
    // Runs an event now (event.tick).
    void RaiseNow(ScriptEvent event, std::vector<script::Value> args);

    // Hooks: the answer, or the engine's default when no script answers.
    float Damage(std::uint32_t victim, std::uint32_t attacker, float amount);
    bool AllowPickup(std::uint32_t tank, PickupType type);
    bool AllowLoadout(std::uint32_t tank);

    void BeginTick();
    // A debugger has paused the scripts: true while they stay paused (it
    // resumes them first if the debugger says so).
    bool Held();
    void Update(float dt)
    {
        m_runtime.Update(dt);
    }
    void ResetMatch()
    {
        m_runtime.ResetMatch();
    }
    void ForgetTank(std::uint32_t id)
    {
        m_runtime.ForgetTank(id);
    }

    [[nodiscard]] const script::Runtime& GetRuntime() const
    {
        return m_runtime;
    }
    [[nodiscard]] script::Runtime& GetRuntime()
    {
        return m_runtime;
    }
    [[nodiscard]] std::size_t ErrorCount() const
    {
        return m_runtime.ErrorCount() + m_ownErrors;
    }
    std::function<void(bool error, const std::string& line)> sink;

    // script::Host
    void CallNode(const script::NodeDecl& node, const script::Value* in, script::Value* out,
                  std::uint32_t given) override;
    std::uint32_t Random() override;
    script::Value HookDefault(std::string_view hook, const std::vector<script::Value>& args) override;
    std::string Describe(script::ValueType type, const script::Value& value) override;
    void Log(const std::string& script, const std::string& text) override;

private:
    World& m_world;
    script::Runtime m_runtime;
    std::array<bool, static_cast<std::size_t>(ScriptEvent::COUNT)> m_wants{};
    std::array<bool, static_cast<std::size_t>(ScriptHook::COUNT)> m_hooks{};
    std::deque<std::pair<ScriptEvent, std::vector<script::Value>>> m_queue;
    bool m_flushing = false;
    std::optional<std::pair<int, std::uint32_t>> m_pendingEnd; // match.end: winner team, tank
    std::size_t m_messagesThisTick = 0;
    std::size_t m_logsThisTick = 0;
    std::size_t m_ownErrors = 0;
    struct Seen
    {
        std::uint64_t lastTick = 0;
        std::size_t heldBack = 0;
    };
    std::map<std::string, Seen> m_seen; // error text -> when last logged

    void ApplyPendingEnd();
    void Error(const std::string& key, const std::string& text);
    void Emit(bool isError, const std::string& line);
    Tank* FindTank(const script::Value& v) const;
    Flag* FindFlag(const script::Value& v) const;
    [[nodiscard]] bool ValidTeam(int team) const;
    void Message(ScriptMessage::To to, std::uint32_t tank, int team, const std::string& text);
};

} // namespace tg::sim
