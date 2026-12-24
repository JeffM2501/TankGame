#pragma once

// The bridge between a World and its scripts: the game side of the script
// host (every query and action node), the events and hooks the World raises,
// and script logging. World owns one when scripts are set (World::setScripts).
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

namespace tg::sim {

enum class ScriptEvent : std::uint8_t {
    MatchStarted,
    MatchEnded,      // winner team, winner tank
    TimeLimit,
    Tick,            // dt
    PlayerJoined,    // tank
    PlayerLeft,      // tank
    TankSpawned,     // tank
    TankDamaged,     // victim, attacker, amount
    TankDestroyed,   // victim, killer
    PickupCollected, // tank, kind
    FlagTouched,     // tank, flag
    FlagBaseTouched, // tank, team
    TriggerEntered,  // tank, trigger entity
    TriggerLeft,     // tank, trigger entity
    Count,
};

enum class ScriptHook : std::uint8_t { Damage, AllowPickup, AllowLoadout, AllowMatchEnd, Count };

[[nodiscard]] const char* scriptEventType(ScriptEvent event); // "event.tick"...
[[nodiscard]] const char* scriptHookType(ScriptHook hook);    // "hook.damage"...
[[nodiscard]] const char* pickupKindName(PickupType type);     // "armor", "ammo"

class WorldScripts final : public script::Host {
public:
    WorldScripts(World& world, std::vector<std::shared_ptr<const script::Program>> layers);

    [[nodiscard]] bool wants(ScriptEvent event) const { return m_wants[static_cast<std::size_t>(event)]; }
    [[nodiscard]] bool hooks(ScriptHook hook) const { return m_hooks[static_cast<std::size_t>(hook)]; }

    // Queues an event for the next flush (only call when wants(event)).
    void queue(ScriptEvent event, std::vector<script::Value> args);
    // Runs queued events (and what they queue in turn), then a pending match end.
    void flush();
    // Runs an event now (event.tick).
    void raiseNow(ScriptEvent event, std::vector<script::Value> args);

    // Hooks: the answer, or the engine's default when no script answers.
    float damage(std::uint32_t victim, std::uint32_t attacker, float amount);
    bool allowPickup(std::uint32_t tank, PickupType type);
    bool allowLoadout(std::uint32_t tank);

    void beginTick();
    // A debugger has paused the scripts: true while they stay paused (it
    // resumes them first if the debugger says so).
    bool held();
    void update(float dt) { m_runtime.update(dt); }
    void resetMatch() { m_runtime.resetMatch(); }
    void forgetTank(std::uint32_t id) { m_runtime.forgetTank(id); }

    [[nodiscard]] const script::Runtime& runtime() const { return m_runtime; }
    [[nodiscard]] script::Runtime& runtime() { return m_runtime; }
    [[nodiscard]] std::size_t errorCount() const { return m_runtime.errorCount() + m_ownErrors; }
    std::function<void(bool error, const std::string& line)> sink;

    // script::Host
    void call(const script::NodeDecl& node, const script::Value* in, script::Value* out, std::uint32_t given) override;
    std::uint32_t random() override;
    script::Value hookDefault(std::string_view hook, const std::vector<script::Value>& args) override;
    std::string describe(script::ValueType type, const script::Value& value) override;
    void log(const std::string& script, const std::string& text) override;

private:
    World& m_world;
    script::Runtime m_runtime;
    std::array<bool, static_cast<std::size_t>(ScriptEvent::Count)> m_wants{};
    std::array<bool, static_cast<std::size_t>(ScriptHook::Count)> m_hooks{};
    std::deque<std::pair<ScriptEvent, std::vector<script::Value>>> m_queue;
    bool m_flushing = false;
    std::optional<std::pair<int, std::uint32_t>> m_pendingEnd; // match.end: winner team, tank
    std::size_t m_messagesThisTick = 0;
    std::size_t m_logsThisTick = 0;
    std::size_t m_ownErrors = 0;
    struct Seen {
        std::uint64_t lastTick = 0;
        std::size_t heldBack = 0;
    };
    std::map<std::string, Seen> m_seen; // error text -> when last logged

    void applyPendingEnd();
    void error(const std::string& key, const std::string& text);
    void emit(bool isError, const std::string& line);
    Tank* tank(const script::Value& v) const;
    Flag* flag(const script::Value& v) const;
    [[nodiscard]] bool validTeam(int team) const;
    void message(ScriptMessage::To to, std::uint32_t tank, int team, const std::string& text);
};

} // namespace tg::sim
