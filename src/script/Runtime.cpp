#include "script/Runtime.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>

namespace tg::script {

std::string Host::describe(ValueType type, const Value& value)
{
    switch (type.base) {
    case BaseType::Team: {
        static const char* names[] = {"red", "blue", "green", "yellow"};
        return value.i >= 0 && value.i < 4 ? names[value.i] : "no team";
    }
    case BaseType::Tank: return value.i ? "tank " + std::to_string(value.tankId()) : "no tank";
    case BaseType::Flag: return value.i >= 0 ? "flag " + std::to_string(value.i) : "no flag";
    case BaseType::Entity: return value.i >= 0 ? "entity " + std::to_string(value.i) : "no entity";
    default: return {};
    }
}

void Host::log(const std::string&, const std::string&) {}

std::string ScriptError::text() const
{
    std::string s = "script '" + script + "'";
    if (!node.empty())
        s += " node '" + node + "'";
    if (!event.empty())
        s += " (in " + event + ")";
    return s + ": " + message;
}

struct Runtime::Frame {
    std::vector<Value> regs;
    std::vector<std::int32_t> returns;
    std::int32_t pc = 0;
    std::string what;               // the event or hook it runs for
    std::string hookName;           // when answering a hook
    std::vector<Value> hookArgs;
    Value* answer = nullptr;        // where hook.return writes (null once delayed)
    bool* answered = nullptr;
    std::size_t used = 0;           // instructions this run
    std::int32_t node = -1;         // the node it is in (for the debugger)
    std::uint64_t run = 0;
};

struct Runtime::Pending {
    Frame frame;
    double wake = 0.0;
    std::uint64_t sequence = 0;
};

struct Runtime::Paused {
    std::size_t layer = 0;
    Frame frame;
};

struct Runtime::Instance {
    struct Timer {
        double due = 0.0;
        double interval = 0.0;
        bool repeat = false;
        std::uint64_t sequence = 0;
    };
    std::shared_ptr<const Program> program;
    std::vector<Value> roomVars;
    std::unordered_map<std::uint32_t, std::vector<Value>> tankVars;
    std::vector<std::uint8_t> state;
    std::vector<Pending> pending;
    std::map<std::string, Timer> timers;

    void reset()
    {
        roomVars = program->initialVariables;
        tankVars.clear();
        state.assign(program->stateInitial.begin(), program->stateInitial.end());
        pending.clear();
        timers.clear();
    }
};

Runtime::Runtime(Host& host, RuntimeLimits limits) : m_host(host), m_limits(limits) {}

Runtime::~Runtime() = default;

void Runtime::add(std::shared_ptr<const Program> program)
{
    auto inst = std::make_unique<Instance>();
    inst->program = std::move(program);
    inst->reset();
    m_layers.push_back(std::move(inst));
}

std::size_t Runtime::layers() const
{
    return m_layers.size();
}

const Program& Runtime::program(std::size_t layer) const
{
    return *m_layers.at(layer)->program;
}

bool Runtime::handlesEvent(std::string_view event) const
{
    return std::any_of(m_layers.begin(), m_layers.end(),
                       [&](const auto& l) { return l->program->handlesEvent(event); });
}

bool Runtime::handlesHook(std::string_view hook) const
{
    return std::any_of(m_layers.begin(), m_layers.end(), [&](const auto& l) { return l->program->handlesHook(hook); });
}

std::size_t Runtime::pendingDelays(std::size_t layer) const
{
    return m_layers.at(layer)->pending.size();
}

Value Runtime::variable(std::size_t layer, std::string_view name, std::uint32_t tank) const
{
    const Instance& inst = *m_layers.at(layer);
    const int index = inst.program->findVariable(name);
    if (index < 0)
        return {};
    const auto i = static_cast<std::size_t>(index);
    if (inst.program->variables[i].scope == VariableScope::Room)
        return inst.roomVars[i];
    const auto it = inst.tankVars.find(tank);
    return it == inst.tankVars.end() ? inst.program->initialVariables[i] : it->second[i];
}

void Runtime::report(std::size_t layer, std::int32_t node, std::string_view what, std::string message)
{
    ++m_errorCount;
    if (!onError)
        return;
    const Program& p = *m_layers[layer]->program;
    ScriptError e;
    e.script = p.name;
    if (node >= 0 && static_cast<std::size_t>(node) < p.nodeIds.size())
        e.node = p.nodeIds[static_cast<std::size_t>(node)];
    e.event = std::string(what);
    e.message = std::move(message);
    onError(e);
}

void Runtime::beginTick()
{
    m_tickUsed = 0;
    m_tickExhausted = false;
}

void Runtime::resetMatch()
{
    for (auto& inst : m_layers)
        inst->reset();
}

void Runtime::forgetTank(std::uint32_t id)
{
    for (auto& inst : m_layers)
        inst->tankVars.erase(id);
}

void Runtime::raise(std::string_view event, const std::vector<Value>& args)
{
    // Programs stay as long as the runtime (shared), so their entries can be pointed at.
    std::deque<Start> starts;
    for (std::size_t layer = 0; layer < m_layers.size(); ++layer) {
        const auto& program = m_layers[layer]->program;
        const auto it = program->events.find(event);
        if (it == program->events.end())
            continue;
        for (const Entry& entry : it->second)
            starts.push_back({layer, &entry, args, std::string(event)});
    }
    runStarts(std::move(starts));
}

void Runtime::runStarts(std::deque<Start> starts)
{
    while (!starts.empty()) {
        if (m_paused) { // held, ahead of anything held later
            while (!starts.empty()) {
                m_held.push_front(std::move(starts.back()));
                starts.pop_back();
            }
            return;
        }
        Start s = std::move(starts.front());
        starts.pop_front();
        start(s.layer, *s.entry, s.args, s.what, nullptr, nullptr);
    }
}

void Runtime::resume()
{
    if (!m_paused)
        return;
    const std::unique_ptr<Paused> paused = std::move(m_paused);
    ++m_depth;
    executeRun(paused->layer, paused->frame);
    --m_depth;
    runStarts(std::exchange(m_held, {}));
}

bool Runtime::enterNode(std::size_t layer, Frame& frame, std::int32_t node)
{
    if (!m_debugger) {
        frame.node = node;
        return false;
    }
    if (frame.node >= 0)
        leaveNode(layer, frame);
    frame.node = node;
    if (node < 0)
        return false;
    NodeVisit v;
    v.layer = layer;
    v.program = m_layers[layer]->program.get();
    v.node = node;
    v.regs = &frame.regs;
    v.what = frame.what;
    v.run = frame.run;
    v.depth = frame.returns.size();
    v.canPause = !m_paused && frame.answer == nullptr && m_depth == 1;
    if (!m_debugger->beforeNode(v) || !v.canPause)
        return false;
    m_paused = std::make_unique<Paused>();
    m_paused->layer = layer;
    m_paused->frame = std::move(frame);
    v.regs = &m_paused->frame.regs;
    v.what = m_paused->frame.what;
    m_debugger->paused(v);
    return true;
}

void Runtime::leaveNode(std::size_t layer, const Frame& frame)
{
    if (!m_debugger || frame.node < 0)
        return;
    NodeVisit v;
    v.layer = layer;
    v.program = m_layers[layer]->program.get();
    v.node = frame.node;
    v.regs = &frame.regs;
    v.what = frame.what;
    v.run = frame.run;
    v.depth = frame.returns.size();
    m_debugger->afterNode(v);
}

void Runtime::executeRun(std::size_t layer, Frame& frame)
{
    m_pausedNow = false;
    execute(layer, frame);
    if (m_pausedNow) { // the frame has moved into m_paused
        m_pausedNow = false;
        return;
    }
    leaveNode(layer, frame);
}

Value Runtime::hook(std::string_view hook, const std::vector<Value>& args)
{
    return hookBelow(m_layers.size(), hook, args);
}

Value Runtime::hookBelow(std::size_t layerEnd, std::string_view hook, const std::vector<Value>& args)
{
    for (std::size_t layer = layerEnd; layer-- > 0;) {
        const auto program = m_layers[layer]->program;
        const auto it = program->hooks.find(hook);
        if (it == program->hooks.end())
            continue;
        Value answer;
        bool answered = false;
        start(layer, it->second, args, hook, &answer, &answered);
        if (answered)
            return answer;
        // No answer (no hook.return reached, stopped, or delayed): ask the layer below.
        return hookBelow(layer, hook, args);
    }
    return m_host.hookDefault(hook, args);
}

void Runtime::start(std::size_t layer, const Entry& entry, const std::vector<Value>& args, std::string_view what,
                    Value* answer, bool* answered)
{
    if (m_tickExhausted)
        return;
    if (m_depth >= m_limits.depth) {
        report(layer, entry.node, what,
               "runs nested more than " + std::to_string(m_limits.depth) +
                   " deep (scripts raising events that run scripts...); stopped");
        return;
    }
    const Program& p = *m_layers[layer]->program;
    Frame frame;
    frame.regs = p.registers;
    for (std::size_t k = 0; k < entry.args.size() && k < args.size(); ++k)
        frame.regs[static_cast<std::size_t>(entry.args[k])] = args[k];
    frame.pc = entry.pc;
    frame.what = std::string(what);
    frame.run = ++m_runs;
    if (answer) {
        frame.hookName = std::string(what);
        frame.hookArgs = args;
        frame.answer = answer;
        frame.answered = answered;
    }
    ++m_depth;
    if (!enterNode(layer, frame, entry.node)) // the event node itself
        executeRun(layer, frame);
    --m_depth;
}

void Runtime::update(float dt)
{
    if (!(dt > 0.0f) || m_paused) // time stands still while paused
        return;
    m_time += static_cast<double>(dt);
    for (std::size_t layer = 0; layer < m_layers.size() && !m_paused; ++layer) {
        Instance& inst = *m_layers[layer];
        // Timers that are due, earliest first.
        std::vector<std::pair<std::pair<double, std::uint64_t>, std::string>> due;
        for (const auto& [name, t] : inst.timers)
            if (t.due <= m_time)
                due.push_back({{t.due, t.sequence}, name});
        std::sort(due.begin(), due.end());
        for (const auto& [key, name] : due) {
            if (m_paused)
                break; // the rest stay due
            auto it = inst.timers.find(name);
            if (it == inst.timers.end())
                continue; // stopped by an earlier timer's run
            if (it->second.repeat) {
                it->second.due += it->second.interval;
                if (it->second.due <= m_time)
                    it->second.due = m_time + it->second.interval;
            } else {
                inst.timers.erase(it);
            }
            const auto entries = inst.program->events.find("event.timer");
            if (entries != inst.program->events.end()) {
                std::deque<Start> starts;
                for (const Entry& entry : entries->second)
                    starts.push_back({layer, &entry, {Value::text(name)}, "event.timer"});
                runStarts(std::move(starts));
            }
        }
        if (m_paused)
            break;
        // Delays that are due, earliest first.
        std::vector<Pending> ready;
        for (auto it = inst.pending.begin(); it != inst.pending.end();) {
            if (it->wake <= m_time) {
                ready.push_back(std::move(*it));
                it = inst.pending.erase(it);
            } else {
                ++it;
            }
        }
        std::sort(ready.begin(), ready.end(), [](const Pending& a, const Pending& b) {
            return a.wake != b.wake ? a.wake < b.wake : a.sequence < b.sequence;
        });
        for (std::size_t k = 0; k < ready.size(); ++k) {
            Pending& p = ready[k];
            if (m_paused) { // the rest wait on
                for (; k < ready.size(); ++k)
                    inst.pending.push_back(std::move(ready[k]));
                break;
            }
            if (m_tickExhausted)
                break;
            p.frame.used = 0;
            ++m_depth;
            executeRun(layer, p.frame);
            --m_depth;
        }
    }
}

namespace {

float fin(float x)
{
    return std::isfinite(x) ? x : 0.0f;
}

glm::vec3 fin(const glm::vec3& v)
{
    return {fin(v.x), fin(v.y), fin(v.z)};
}

std::int32_t wrapAdd(std::int32_t a, std::int32_t b)
{
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) + static_cast<std::uint32_t>(b));
}

std::int32_t wrapSub(std::int32_t a, std::int32_t b)
{
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) - static_cast<std::uint32_t>(b));
}

std::int32_t wrapMul(std::int32_t a, std::int32_t b)
{
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(static_cast<std::int64_t>(a) * b));
}

std::int32_t toInt(double x)
{
    if (!std::isfinite(x))
        return 0;
    return static_cast<std::int32_t>(std::clamp(x, -2147483648.0, 2147483647.0));
}

std::string formatFloat(float f)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%g", static_cast<double>(f));
    return buf;
}

} // namespace

std::string Runtime::format(ValueType type, const Value& v) const
{
    if (type.list)
        return "[" + std::to_string(v.size()) + " items]";
    switch (type.base) {
    case BaseType::Bool: return v.asBool() ? "true" : "false";
    case BaseType::Int: return std::to_string(v.i);
    case BaseType::Float: return formatFloat(v.f);
    case BaseType::Vec3: return "(" + formatFloat(v.v.x) + ", " + formatFloat(v.v.y) + ", " + formatFloat(v.v.z) + ")";
    case BaseType::String: return v.str();
    default: return m_host.describe(type, v);
    }
}

void Runtime::evalCall(Instance& inst, Frame& frame, const Call& call)
{
    auto in = [&](std::size_t k) -> const Value& { return frame.regs[static_cast<std::size_t>(call.in[k])]; };
    auto out = [&](std::size_t k) -> Value& { return frame.regs[static_cast<std::size_t>(call.out[k])]; };
    const ValueType t = call.t;
    const bool isInt = t.base == BaseType::Int;
    const bool isFloat = t.base == BaseType::Float;
    const ValueType item{t.base, false};

    switch (call.core) {
    case Core::Host: {
        // Inputs and outputs through small local arrays (host nodes have a handful of pins).
        std::vector<Value> args(call.in.size());
        for (std::size_t k = 0; k < call.in.size(); ++k)
            args[k] = in(k);
        std::vector<Value> results;
        results.reserve(call.out.size());
        for (const PinDecl& p : call.decl->outputs)
            if (!p.type.isExec())
                results.push_back(Value::zero(p.type));
        m_host.call(*call.decl, args.data(), results.data(), call.given);
        for (std::size_t k = 0; k < call.out.size(); ++k)
            out(k) = std::move(results[k]);
        return;
    }
    case Core::MathAdd:
        if (isInt)
            out(0) = Value::integer(wrapAdd(in(0).i, in(1).i));
        else if (isFloat)
            out(0) = Value::number(fin(in(0).f + in(1).f));
        else
            out(0) = Value::vector(fin(in(0).v + in(1).v));
        return;
    case Core::MathSubtract:
        if (isInt)
            out(0) = Value::integer(wrapSub(in(0).i, in(1).i));
        else if (isFloat)
            out(0) = Value::number(fin(in(0).f - in(1).f));
        else
            out(0) = Value::vector(fin(in(0).v - in(1).v));
        return;
    case Core::MathMultiply:
        out(0) = isInt ? Value::integer(wrapMul(in(0).i, in(1).i)) : Value::number(fin(in(0).f * in(1).f));
        return;
    case Core::MathDivide:
        if (isInt) {
            const std::int32_t a = in(0).i, b = in(1).i;
            out(0) = Value::integer(b == 0 ? 0 : (b == -1 ? wrapSub(0, a) : a / b));
        } else {
            out(0) = Value::number(in(1).f == 0.0f ? 0.0f : fin(in(0).f / in(1).f));
        }
        return;
    case Core::MathModulo: {
        const std::int32_t a = in(0).i, b = in(1).i;
        out(0) = Value::integer(b == 0 || b == -1 ? 0 : a % b);
        return;
    }
    case Core::MathNegate:
        if (isInt)
            out(0) = Value::integer(wrapSub(0, in(0).i));
        else if (isFloat)
            out(0) = Value::number(-in(0).f);
        else
            out(0) = Value::vector(-in(0).v);
        return;
    case Core::MathAbs:
        out(0) = isInt ? Value::integer(in(0).i < 0 ? wrapSub(0, in(0).i) : in(0).i) : Value::number(std::abs(in(0).f));
        return;
    case Core::MathMin:
        out(0) = isInt ? Value::integer(std::min(in(0).i, in(1).i)) : Value::number(std::min(in(0).f, in(1).f));
        return;
    case Core::MathMax:
        out(0) = isInt ? Value::integer(std::max(in(0).i, in(1).i)) : Value::number(std::max(in(0).f, in(1).f));
        return;
    case Core::MathClamp:
        // max(low, min(value, high)): defined even when low > high.
        if (isInt)
            out(0) = Value::integer(std::max(in(1).i, std::min(in(0).i, in(2).i)));
        else
            out(0) = Value::number(std::max(in(1).f, std::min(in(0).f, in(2).f)));
        return;
    case Core::MathScale: out(0) = Value::vector(fin(in(0).v * in(1).f)); return;
    case Core::MathDistance: out(0) = Value::number(fin(glm::distance(in(0).v, in(1).v))); return;
    case Core::RandomFloat: {
        const float u = static_cast<float>(m_host.random() >> 8) * (1.0f / 16777216.0f);
        out(0) = Value::number(fin(in(0).f + (in(1).f - in(0).f) * u));
        return;
    }
    case Core::RandomInt: {
        std::int64_t lo = in(0).i, hi = in(1).i;
        if (lo > hi)
            std::swap(lo, hi);
        const auto span = static_cast<std::uint64_t>(hi - lo + 1);
        out(0) = Value::integer(static_cast<std::int32_t>(lo + static_cast<std::int64_t>(m_host.random() % span)));
        return;
    }
    case Core::ToFloat: out(0) = Value::number(static_cast<float>(in(0).i)); return;
    case Core::Round: {
        const double x = in(0).f;
        const std::string& mode = in(1).str();
        const double r = mode == "down" ? std::floor(x) : mode == "up" ? std::ceil(x)
                                                        : mode == "toward_zero" ? std::trunc(x) : std::round(x);
        out(0) = Value::integer(toInt(r));
        return;
    }
    case Core::VecMake: out(0) = Value::vector(fin(glm::vec3(in(0).f, in(1).f, in(2).f))); return;
    case Core::VecSplit:
        out(0) = Value::number(in(0).v.x);
        out(1) = Value::number(in(0).v.y);
        out(2) = Value::number(in(0).v.z);
        return;
    case Core::Equal: out(0) = Value::boolean(Value::equal(t, in(0), in(1))); return;
    case Core::NotEqual: out(0) = Value::boolean(!Value::equal(t, in(0), in(1))); return;
    case Core::Less: out(0) = Value::boolean(isInt ? in(0).i < in(1).i : in(0).f < in(1).f); return;
    case Core::LessEqual: out(0) = Value::boolean(isInt ? in(0).i <= in(1).i : in(0).f <= in(1).f); return;
    case Core::Greater: out(0) = Value::boolean(isInt ? in(0).i > in(1).i : in(0).f > in(1).f); return;
    case Core::GreaterEqual: out(0) = Value::boolean(isInt ? in(0).i >= in(1).i : in(0).f >= in(1).f); return;
    case Core::And: out(0) = Value::boolean(in(0).asBool() && in(1).asBool()); return;
    case Core::Or: out(0) = Value::boolean(in(0).asBool() || in(1).asBool()); return;
    case Core::Not: out(0) = Value::boolean(!in(0).asBool()); return;
    case Core::Select: out(0) = in(0).asBool() ? in(1) : in(2); return;
    case Core::TextJoin: {
        std::string s = in(0).str() + in(1).str();
        if (s.size() > m_limits.stringLength)
            s.resize(m_limits.stringLength);
        out(0) = Value::text(std::move(s));
        return;
    }
    case Core::TextFrom: {
        out(0) = Value::text(format(t, in(0)));
        return;
    }
    case Core::ListLength: out(0) = Value::integer(static_cast<std::int32_t>(in(0).size())); return;
    case Core::ListGet: {
        const Value& l = in(0);
        const std::int32_t k = in(1).i;
        out(0) = k >= 0 && static_cast<std::size_t>(k) < l.size() ? (*l.list)[static_cast<std::size_t>(k)]
                                                                   : Value::zero(item);
        return;
    }
    case Core::ListContains: {
        const Value& l = in(0);
        bool found = false;
        for (std::size_t k = 0; k < l.size() && !found; ++k)
            found = Value::equal(item, (*l.list)[k], in(1));
        out(0) = Value::boolean(found);
        return;
    }
    case Core::ListRandom: {
        const Value& l = in(0);
        out(0) = l.size() ? (*l.list)[m_host.random() % l.size()] : Value::zero(item);
        return;
    }
    case Core::VarGet: {
        const auto v = static_cast<std::size_t>(call.variable);
        if (!call.perTank) {
            out(0) = inst.roomVars[v];
            return;
        }
        const auto it = inst.tankVars.find(in(0).tankId());
        out(0) = it == inst.tankVars.end() ? inst.program->initialVariables[v] : it->second[v];
        return;
    }
    case Core::VarSet: {
        const auto v = static_cast<std::size_t>(call.variable);
        const Value& value = in(1);
        if (!call.perTank) {
            inst.roomVars[v] = value;
        } else if (const std::uint32_t id = in(0).tankId(); id != 0) {
            auto it = inst.tankVars.find(id);
            if (it == inst.tankVars.end())
                it = inst.tankVars.emplace(id, inst.program->initialVariables).first;
            it->second[v] = value;
        }
        out(0) = value;
        return;
    }
    case Core::TimerStart: {
        const std::string& name = in(0).str();
        const double seconds = std::clamp(static_cast<double>(fin(in(1).f)), 0.0, 86400.0);
        if (!inst.timers.contains(name) && inst.timers.size() >= m_limits.timers)
            throw std::runtime_error("more than " + std::to_string(m_limits.timers) + " timers");
        Instance::Timer& timer = inst.timers[name];
        timer.due = m_time + seconds;
        timer.interval = std::max(seconds, 1.0 / 60.0);
        timer.repeat = in(2).asBool();
        timer.sequence = m_sequence++;
        return;
    }
    case Core::TimerStop: inst.timers.erase(in(0).str()); return;
    case Core::DebugLog: m_host.log(inst.program->name, in(0).str()); return;
    case Core::TanksNone: out(0) = Value::tank(0); return;
    }
}

void Runtime::execute(std::size_t layer, Frame& frame)
{
    Instance& inst = *m_layers[layer];
    const std::shared_ptr<const Program> keep = inst.program; // stays alive however the run ends
    const Program& p = *keep;
    const auto codeSize = static_cast<std::int32_t>(p.code.size());
    for (;;) {
        if (frame.pc < 0 || frame.pc >= codeSize) {
            report(layer, -1, frame.what, "jumped outside the program (a compiler bug); stopped");
            return;
        }
        if (const std::int32_t node = p.code[static_cast<std::size_t>(frame.pc)].node;
            m_debugger && node >= 0 && node != frame.node && enterNode(layer, frame, node)) {
            m_pausedNow = true; // the frame has moved into m_paused: don't touch it
            return;
        }
        if (++frame.used > m_limits.runInstructions) {
            report(layer, p.code[static_cast<std::size_t>(frame.pc)].node, frame.what,
                   "used more than " + std::to_string(m_limits.runInstructions) +
                       " instructions in one run (a loop that never ends?); stopped");
            return;
        }
        if (++m_tickUsed > m_limits.tickInstructions) {
            if (!m_tickExhausted)
                report(layer, p.code[static_cast<std::size_t>(frame.pc)].node, frame.what,
                       "the room's script budget for this tick (" + std::to_string(m_limits.tickInstructions) +
                           " instructions) is used up; runs stop until the next tick");
            m_tickExhausted = true;
            return;
        }
        const Instr& ins = p.code[static_cast<std::size_t>(frame.pc)];
        ++frame.pc;
        switch (ins.op) {
        case Op::Eval:
            try {
                evalCall(inst, frame, p.calls[static_cast<std::size_t>(ins.a)]);
            } catch (const std::exception& e) {
                report(layer, ins.node, frame.what, std::string(e.what()) + "; stopped");
                return;
            }
            break;
        case Op::Convert:
            frame.regs[static_cast<std::size_t>(ins.a)] =
                Value::number(static_cast<float>(frame.regs[static_cast<std::size_t>(ins.b)].i));
            break;
        case Op::Jump: frame.pc = ins.a; break;
        case Op::JumpIfFalse:
            if (!frame.regs[static_cast<std::size_t>(ins.a)].asBool())
                frame.pc = ins.b;
            break;
        case Op::PushReturn:
            if (frame.returns.size() >= 1024) {
                report(layer, ins.node, frame.what, "chains nested too deep; stopped");
                return;
            }
            frame.returns.push_back(ins.a);
            break;
        case Op::Return:
            if (frame.returns.empty())
                return;
            frame.pc = frame.returns.back();
            frame.returns.pop_back();
            break;
        case Op::ForEachStart: {
            const Loop& loop = p.loops[static_cast<std::size_t>(ins.a)];
            frame.regs[static_cast<std::size_t>(loop.list)] = frame.regs[static_cast<std::size_t>(ins.b)];
            frame.regs[static_cast<std::size_t>(loop.counter)] = Value::integer(-1);
            break;
        }
        case Op::ForEachNext: {
            const Loop& loop = p.loops[static_cast<std::size_t>(ins.a)];
            Value& counter = frame.regs[static_cast<std::size_t>(loop.counter)];
            const Value& list = frame.regs[static_cast<std::size_t>(loop.list)];
            ++counter.i;
            if (counter.i < 0 || static_cast<std::size_t>(counter.i) >= list.size()) {
                frame.pc = ins.b;
                break;
            }
            frame.regs[static_cast<std::size_t>(loop.item)] = (*list.list)[static_cast<std::size_t>(counter.i)];
            frame.regs[static_cast<std::size_t>(loop.index)] = Value::integer(counter.i);
            break;
        }
        case Op::Delay: {
            if (inst.pending.size() >= m_limits.pendingDelays) {
                report(layer, ins.node, frame.what,
                       "more than " + std::to_string(m_limits.pendingDelays) + " delays waiting; this one is dropped");
                return;
            }
            const double seconds =
                std::clamp(static_cast<double>(fin(frame.regs[static_cast<std::size_t>(ins.a)].f)), 0.0, 86400.0);
            Pending pending;
            pending.frame = frame;
            pending.frame.pc = ins.b;
            pending.frame.answer = nullptr; // a delayed hook chain can't answer any more
            pending.frame.answered = nullptr;
            if (pending.frame.what.find("(after a delay)") == std::string::npos)
                pending.frame.what += " (after a delay)";
            pending.wake = m_time + seconds;
            pending.sequence = m_sequence++;
            inst.pending.push_back(std::move(pending));
            return;
        }
        case Op::GateEnter:
            if (!inst.state[static_cast<std::size_t>(ins.a)]) {
                if (frame.returns.empty())
                    return;
                frame.pc = frame.returns.back();
                frame.returns.pop_back();
            }
            break;
        case Op::GateSet: {
            auto& s = inst.state[static_cast<std::size_t>(ins.a)];
            s = ins.b == 2 ? !s : static_cast<std::uint8_t>(ins.b);
            if (frame.returns.empty())
                return;
            frame.pc = frame.returns.back();
            frame.returns.pop_back();
            break;
        }
        case Op::OnceEnter: {
            auto& s = inst.state[static_cast<std::size_t>(ins.a)];
            if (s) {
                if (frame.returns.empty())
                    return;
                frame.pc = frame.returns.back();
                frame.returns.pop_back();
            } else {
                s = 1;
            }
            break;
        }
        case Op::OnceReset:
            inst.state[static_cast<std::size_t>(ins.a)] = 0;
            if (frame.returns.empty())
                return;
            frame.pc = frame.returns.back();
            frame.returns.pop_back();
            break;
        case Op::HookReturn:
            if (frame.answer) {
                *frame.answer = frame.regs[static_cast<std::size_t>(ins.a)];
                *frame.answered = true;
            }
            return;
        case Op::CallPrevious:
            frame.regs[static_cast<std::size_t>(ins.a)] =
                frame.hookName.empty() ? Value{} : hookBelow(layer, frame.hookName, frame.hookArgs);
            if (m_tickExhausted)
                return;
            break;
        }
    }
}

} // namespace tg::script
