#include "script/Runtime.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>

namespace tg::script
{

std::string Host::Describe(ValueType type, const Value& value)
{
    switch (type.base)
    {
    case BaseType::TEAM:
    {
        static const char* names[] = {"red", "blue", "green", "yellow"};
        return value.i >= 0 && value.i < 4 ? names[value.i] : "no team";
    }
    case BaseType::TANK:
        return value.i ? "tank " + std::to_string(value.TankId()) : "no tank";
    case BaseType::FLAG:
        return value.i >= 0 ? "flag " + std::to_string(value.i) : "no flag";
    case BaseType::ENTITY:
        return value.i >= 0 ? "entity " + std::to_string(value.i) : "no entity";
    default:
        return {};
    }
}

void Host::Log(const std::string&, const std::string&)
{
}

std::string ScriptError::Text() const
{
    std::string s = "script '" + script + "'";
    if (!node.empty())
    {
        s += " node '" + node + "'";
    }
    if (!event.empty())
    {
        s += " (in " + event + ")";
    }
    return s + ": " + message;
}

struct Runtime::Frame
{
    std::vector<Value> regs;
    std::vector<std::int32_t> returns;
    std::int32_t pc = 0;
    std::string what;     // the event or hook it runs for
    std::string hookName; // when answering a hook
    std::vector<Value> hookArgs;
    Value* answer = nullptr; // where hook.return writes (null once delayed)
    bool* answered = nullptr;
    std::size_t used = 0;   // instructions this run
    std::int32_t node = -1; // the node it is in (for the debugger)
    bool returned = false;  // ... a function call, after its function ran
    std::uint64_t run = 0;
};

struct Runtime::Pending
{
    Frame frame;
    double wake = 0.0;
    std::uint64_t sequence = 0;
};

struct Runtime::Paused
{
    std::size_t layer = 0;
    Frame frame;
};

struct Runtime::Instance
{
    struct Timer
    {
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

    void Reset()
    {
        roomVars = program->initialVariables;
        tankVars.clear();
        state.assign(program->stateInitial.begin(), program->stateInitial.end());
        pending.clear();
        timers.clear();
    }
};

Runtime::Runtime(Host& host, RuntimeLimits limits) : m_host(host), m_limits(limits)
{
}

Runtime::~Runtime() = default;

void Runtime::Add(std::shared_ptr<const Program> program)
{
    auto inst = std::make_unique<Instance>();
    inst->program = std::move(program);
    inst->Reset();
    m_layers.push_back(std::move(inst));
}

std::size_t Runtime::Layers() const
{
    return m_layers.size();
}

const Program& Runtime::GetProgram(std::size_t layer) const
{
    return *m_layers.at(layer)->program;
}

bool Runtime::HandlesEvent(std::string_view event) const
{
    return std::any_of(m_layers.begin(), m_layers.end(),
                       [&](const auto& l)
                       {
                           return l->program->HandlesEvent(event);
                       });
}

bool Runtime::HandlesHook(std::string_view hook) const
{
    return std::any_of(m_layers.begin(), m_layers.end(),
                       [&](const auto& l)
                       {
                           return l->program->HandlesHook(hook);
                       });
}

std::size_t Runtime::PendingDelays(std::size_t layer) const
{
    return m_layers.at(layer)->pending.size();
}

Value Runtime::GetVariable(std::size_t layer, std::string_view name, std::uint32_t tank) const
{
    const Instance& inst = *m_layers.at(layer);
    const int index = inst.program->FindVariable(name);
    if (index < 0)
    {
        return {};
    }
    const auto i = static_cast<std::size_t>(index);
    if (inst.program->variables[i].scope == VariableScope::ROOM)
    {
        return inst.roomVars[i];
    }
    const auto it = inst.tankVars.find(tank);
    return it == inst.tankVars.end() ? inst.program->initialVariables[i] : it->second[i];
}

void Runtime::Report(std::size_t layer, std::int32_t node, std::string_view what, std::string message)
{
    ++m_errorCount;
    if (!onError)
    {
        return;
    }
    const Program& p = *m_layers[layer]->program;
    ScriptError e;
    e.script = p.name;
    if (node >= 0 && static_cast<std::size_t>(node) < p.nodeIds.size())
    {
        e.node = p.nodeIds[static_cast<std::size_t>(node)];
    }
    e.event = std::string(what);
    e.message = std::move(message);
    onError(e);
}

void Runtime::BeginTick()
{
    m_tickUsed = 0;
    m_tickExhausted = false;
}

void Runtime::ResetMatch()
{
    for (auto& inst : m_layers)
    {
        inst->Reset();
    }
}

void Runtime::ForgetTank(std::uint32_t id)
{
    for (auto& inst : m_layers)
    {
        inst->tankVars.erase(id);
    }
}

void Runtime::Raise(std::string_view event, const std::vector<Value>& args)
{
    // Programs stay as long as the runtime (shared), so their entries can be pointed at.
    std::deque<Start> starts;
    for (std::size_t layer = 0; layer < m_layers.size(); ++layer)
    {
        const auto& program = m_layers[layer]->program;
        const auto it = program->events.find(event);
        if (it == program->events.end())
        {
            continue;
        }
        for (const Entry& entry : it->second)
        {
            starts.push_back({layer, &entry, args, std::string(event)});
        }
    }
    RunStarts(std::move(starts));
}

void Runtime::RunStarts(std::deque<Start> starts)
{
    while (!starts.empty())
    {
        if (m_paused)
        { // held, ahead of anything held later
            while (!starts.empty())
            {
                m_held.push_front(std::move(starts.back()));
                starts.pop_back();
            }
            return;
        }
        Start s = std::move(starts.front());
        starts.pop_front();
        StartRun(s.layer, *s.entry, s.args, s.what, nullptr, nullptr);
    }
}

void Runtime::Resume()
{
    if (!m_paused)
    {
        return;
    }
    const std::unique_ptr<Paused> paused = std::move(m_paused);
    ++m_depth;
    ExecuteRun(paused->layer, paused->frame);
    --m_depth;
    RunStarts(std::exchange(m_held, {}));
}

bool Runtime::EnterNode(std::size_t layer, Frame& frame, std::int32_t node)
{
    if (!m_debugger)
    {
        frame.node = node;
        return false;
    }
    if (frame.node >= 0)
    {
        LeaveNode(layer, frame);
    }
    frame.node = node;
    if (node < 0)
    {
        return false;
    }
    NodeVisit v;
    v.layer = layer;
    v.program = m_layers[layer]->program.get();
    v.node = node;
    v.returned = frame.returned = frame.pc == v.program->nodes[static_cast<std::size_t>(node)].resume;
    v.regs = &frame.regs;
    v.what = frame.what;
    v.run = frame.run;
    v.depth = frame.returns.size();
    v.canPause = !m_paused && frame.answer == nullptr && m_depth == 1;
    if (!m_debugger->OnBeforeNode(v) || !v.canPause)
    {
        return false;
    }
    m_paused = std::make_unique<Paused>();
    m_paused->layer = layer;
    m_paused->frame = std::move(frame);
    v.regs = &m_paused->frame.regs;
    v.what = m_paused->frame.what;
    m_debugger->OnPaused(v);
    return true;
}

void Runtime::LeaveNode(std::size_t layer, const Frame& frame)
{
    if (!m_debugger || frame.node < 0)
    {
        return;
    }
    NodeVisit v;
    v.layer = layer;
    v.program = m_layers[layer]->program.get();
    v.node = frame.node;
    v.returned = frame.returned;
    v.regs = &frame.regs;
    v.what = frame.what;
    v.run = frame.run;
    v.depth = frame.returns.size();
    m_debugger->OnAfterNode(v);
}

void Runtime::ExecuteRun(std::size_t layer, Frame& frame)
{
    m_pausedNow = false;
    Execute(layer, frame);
    if (m_pausedNow)
    { // the frame has moved into m_paused
        m_pausedNow = false;
        return;
    }
    LeaveNode(layer, frame);
}

Value Runtime::Hook(std::string_view hook, const std::vector<Value>& args)
{
    return HookBelow(m_layers.size(), hook, args);
}

Value Runtime::HookBelow(std::size_t layerEnd, std::string_view hook, const std::vector<Value>& args)
{
    for (std::size_t layer = layerEnd; layer-- > 0;)
    {
        const auto program = m_layers[layer]->program;
        const auto it = program->hooks.find(hook);
        if (it == program->hooks.end())
        {
            continue;
        }
        Value answer;
        bool answered = false;
        StartRun(layer, it->second, args, hook, &answer, &answered);
        if (answered)
        {
            return answer;
        }
        // No answer (no hook.return reached, stopped, or delayed): ask the layer below.
        return HookBelow(layer, hook, args);
    }
    return m_host.HookDefault(hook, args);
}

void Runtime::StartRun(std::size_t layer, const Entry& entry, const std::vector<Value>& args, std::string_view what,
                       Value* answer, bool* answered)
{
    if (m_tickExhausted)
    {
        return;
    }
    if (m_depth >= m_limits.depth)
    {
        Report(layer, entry.node, what,
               "runs nested more than " + std::to_string(m_limits.depth) +
                   " deep (scripts raising events that run scripts...); stopped");
        return;
    }
    const Program& p = *m_layers[layer]->program;
    Frame frame;
    frame.regs = p.registers;
    for (std::size_t k = 0; k < entry.args.size() && k < args.size(); ++k)
    {
        frame.regs[static_cast<std::size_t>(entry.args[k])] = args[k];
    }
    frame.pc = entry.pc;
    frame.what = std::string(what);
    frame.run = ++m_runs;
    if (answer)
    {
        frame.hookName = std::string(what);
        frame.hookArgs = args;
        frame.answer = answer;
        frame.answered = answered;
    }
    ++m_depth;
    if (!EnterNode(layer, frame, entry.node)) // the event node itself
    {
        ExecuteRun(layer, frame);
    }
    --m_depth;
}

void Runtime::Update(float dt)
{
    if (!(dt > 0.0f) || m_paused) // time stands still while paused
    {
        return;
    }
    m_time += static_cast<double>(dt);
    for (std::size_t layer = 0; layer < m_layers.size() && !m_paused; ++layer)
    {
        Instance& inst = *m_layers[layer];
        // Timers that are due, earliest first.
        std::vector<std::pair<std::pair<double, std::uint64_t>, std::string>> due;
        for (const auto& [name, t] : inst.timers)
        {
            if (t.due <= m_time)
            {
                due.push_back({{t.due, t.sequence}, name});
            }
        }
        std::sort(due.begin(), due.end());
        for (const auto& [key, name] : due)
        {
            if (m_paused)
            {
                break; // the rest stay due
            }
            auto it = inst.timers.find(name);
            if (it == inst.timers.end())
            {
                continue; // stopped by an earlier timer's run
            }
            if (it->second.repeat)
            {
                it->second.due += it->second.interval;
                if (it->second.due <= m_time)
                {
                    it->second.due = m_time + it->second.interval;
                }
            }
            else
            {
                inst.timers.erase(it);
            }
            const auto entries = inst.program->events.find("event.timer");
            if (entries != inst.program->events.end())
            {
                std::deque<Start> starts;
                for (const Entry& entry : entries->second)
                {
                    starts.push_back({layer, &entry, {Value::Text(name)}, "event.timer"});
                }
                RunStarts(std::move(starts));
            }
        }
        if (m_paused)
        {
            break;
        }
        // Delays that are due, earliest first.
        std::vector<Pending> ready;
        for (auto it = inst.pending.begin(); it != inst.pending.end();)
        {
            if (it->wake <= m_time)
            {
                ready.push_back(std::move(*it));
                it = inst.pending.erase(it);
            }
            else
            {
                ++it;
            }
        }
        std::sort(ready.begin(), ready.end(),
                  [](const Pending& a, const Pending& b)
                  {
                      return a.wake != b.wake ? a.wake < b.wake : a.sequence < b.sequence;
                  });
        for (std::size_t k = 0; k < ready.size(); ++k)
        {
            Pending& p = ready[k];
            if (m_paused)
            { // the rest wait on
                for (; k < ready.size(); ++k)
                {
                    inst.pending.push_back(std::move(ready[k]));
                }
                break;
            }
            if (m_tickExhausted)
            {
                break;
            }
            p.frame.used = 0;
            ++m_depth;
            ExecuteRun(layer, p.frame);
            --m_depth;
        }
    }
}

namespace
{

float Fin(float x)
{
    return std::isfinite(x) ? x : 0.0f;
}

glm::vec3 Fin(const glm::vec3& v)
{
    return {Fin(v.x), Fin(v.y), Fin(v.z)};
}

std::int32_t WrapAdd(std::int32_t a, std::int32_t b)
{
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) + static_cast<std::uint32_t>(b));
}

std::int32_t WrapSub(std::int32_t a, std::int32_t b)
{
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) - static_cast<std::uint32_t>(b));
}

std::int32_t WrapMul(std::int32_t a, std::int32_t b)
{
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(static_cast<std::int64_t>(a) * b));
}

std::int32_t ToInt(double x)
{
    if (!std::isfinite(x))
    {
        return 0;
    }
    return static_cast<std::int32_t>(std::clamp(x, -2147483648.0, 2147483647.0));
}

std::string FormatFloat(float f)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%g", static_cast<double>(f));
    return buf;
}

} // namespace

std::string Runtime::Format(ValueType type, const Value& v) const
{
    if (type.list)
    {
        return "[" + std::to_string(v.Size()) + " items]";
    }
    switch (type.base)
    {
    case BaseType::BOOL:
        return v.AsBool() ? "true" : "false";
    case BaseType::INT:
        return std::to_string(v.i);
    case BaseType::FLOAT:
        return FormatFloat(v.f);
    case BaseType::VEC3:
        return "(" + FormatFloat(v.v.x) + ", " + FormatFloat(v.v.y) + ", " + FormatFloat(v.v.z) + ")";
    case BaseType::STRING:
        return v.Str();
    default:
        return m_host.Describe(type, v);
    }
}

void Runtime::EvalCall(Instance& inst, Frame& frame, const Call& call)
{
    auto in = [&](std::size_t k) -> const Value&
    {
        return frame.regs[static_cast<std::size_t>(call.in[k])];
    };
    auto out = [&](std::size_t k) -> Value&
    {
        return frame.regs[static_cast<std::size_t>(call.out[k])];
    };
    const ValueType t = call.t;
    const bool isInt = t.base == BaseType::INT;
    const bool isFloat = t.base == BaseType::FLOAT;
    const ValueType item{t.base, false};

    switch (call.core)
    {
    case Core::HOST:
    {
        // Inputs and outputs through small local arrays (host nodes have a handful of pins).
        std::vector<Value> args(call.in.size());
        for (std::size_t k = 0; k < call.in.size(); ++k)
        {
            args[k] = in(k);
        }
        std::vector<Value> results;
        results.reserve(call.out.size());
        for (const PinDecl& p : call.decl->outputs)
        {
            if (!p.type.IsExec())
            {
                results.push_back(Value::Zero(p.type));
            }
        }
        m_host.CallNode(*call.decl, args.data(), results.data(), call.given);
        for (std::size_t k = 0; k < call.out.size(); ++k)
        {
            out(k) = std::move(results[k]);
        }
        return;
    }
    case Core::MATH_ADD:
        if (isInt)
        {
            out(0) = Value::Integer(WrapAdd(in(0).i, in(1).i));
        }
        else if (isFloat)
        {
            out(0) = Value::Number(Fin(in(0).f + in(1).f));
        }
        else
        {
            out(0) = Value::Vector(Fin(in(0).v + in(1).v));
        }
        return;
    case Core::MATH_SUBTRACT:
        if (isInt)
        {
            out(0) = Value::Integer(WrapSub(in(0).i, in(1).i));
        }
        else if (isFloat)
        {
            out(0) = Value::Number(Fin(in(0).f - in(1).f));
        }
        else
        {
            out(0) = Value::Vector(Fin(in(0).v - in(1).v));
        }
        return;
    case Core::MATH_MULTIPLY:
        out(0) = isInt ? Value::Integer(WrapMul(in(0).i, in(1).i)) : Value::Number(Fin(in(0).f * in(1).f));
        return;
    case Core::MATH_DIVIDE:
        if (isInt)
        {
            const std::int32_t a = in(0).i, b = in(1).i;
            out(0) = Value::Integer(b == 0 ? 0 : (b == -1 ? WrapSub(0, a) : a / b));
        }
        else
        {
            out(0) = Value::Number(in(1).f == 0.0f ? 0.0f : Fin(in(0).f / in(1).f));
        }
        return;
    case Core::MATH_MODULO:
    {
        const std::int32_t a = in(0).i, b = in(1).i;
        out(0) = Value::Integer(b == 0 || b == -1 ? 0 : a % b);
        return;
    }
    case Core::MATH_NEGATE:
        if (isInt)
        {
            out(0) = Value::Integer(WrapSub(0, in(0).i));
        }
        else if (isFloat)
        {
            out(0) = Value::Number(-in(0).f);
        }
        else
        {
            out(0) = Value::Vector(-in(0).v);
        }
        return;
    case Core::MATH_ABS:
        out(0) = isInt ? Value::Integer(in(0).i < 0 ? WrapSub(0, in(0).i) : in(0).i) : Value::Number(std::abs(in(0).f));
        return;
    case Core::MATH_MIN:
        out(0) = isInt ? Value::Integer(std::min(in(0).i, in(1).i)) : Value::Number(std::min(in(0).f, in(1).f));
        return;
    case Core::MATH_MAX:
        out(0) = isInt ? Value::Integer(std::max(in(0).i, in(1).i)) : Value::Number(std::max(in(0).f, in(1).f));
        return;
    case Core::MATH_CLAMP:
        // max(low, min(value, high)): defined even when low > high.
        if (isInt)
        {
            out(0) = Value::Integer(std::max(in(1).i, std::min(in(0).i, in(2).i)));
        }
        else
        {
            out(0) = Value::Number(std::max(in(1).f, std::min(in(0).f, in(2).f)));
        }
        return;
    case Core::MATH_SCALE:
        out(0) = Value::Vector(Fin(in(0).v * in(1).f));
        return;
    case Core::MATH_DISTANCE:
        out(0) = Value::Number(Fin(glm::distance(in(0).v, in(1).v)));
        return;
    case Core::RANDOM_FLOAT:
    {
        const float u = static_cast<float>(m_host.Random() >> 8) * (1.0f / 16777216.0f);
        out(0) = Value::Number(Fin(in(0).f + (in(1).f - in(0).f) * u));
        return;
    }
    case Core::RANDOM_INT:
    {
        std::int64_t lo = in(0).i, hi = in(1).i;
        if (lo > hi)
        {
            std::swap(lo, hi);
        }
        const auto span = static_cast<std::uint64_t>(hi - lo + 1);
        out(0) = Value::Integer(static_cast<std::int32_t>(lo + static_cast<std::int64_t>(m_host.Random() % span)));
        return;
    }
    case Core::TO_FLOAT:
        out(0) = Value::Number(static_cast<float>(in(0).i));
        return;
    case Core::ROUND:
    {
        const double x = in(0).f;
        const std::string& mode = in(1).Str();
        const double r = mode == "down"          ? std::floor(x)
                         : mode == "up"          ? std::ceil(x)
                         : mode == "toward_zero" ? std::trunc(x)
                                                 : std::round(x);
        out(0) = Value::Integer(ToInt(r));
        return;
    }
    case Core::VEC_MAKE:
        out(0) = Value::Vector(Fin(glm::vec3(in(0).f, in(1).f, in(2).f)));
        return;
    case Core::VEC_SPLIT:
        out(0) = Value::Number(in(0).v.x);
        out(1) = Value::Number(in(0).v.y);
        out(2) = Value::Number(in(0).v.z);
        return;
    case Core::EQUAL:
        out(0) = Value::Boolean(Value::Equal(t, in(0), in(1)));
        return;
    case Core::NOT_EQUAL:
        out(0) = Value::Boolean(!Value::Equal(t, in(0), in(1)));
        return;
    case Core::LESS:
        out(0) = Value::Boolean(isInt ? in(0).i < in(1).i : in(0).f < in(1).f);
        return;
    case Core::LESS_EQUAL:
        out(0) = Value::Boolean(isInt ? in(0).i <= in(1).i : in(0).f <= in(1).f);
        return;
    case Core::GREATER:
        out(0) = Value::Boolean(isInt ? in(0).i > in(1).i : in(0).f > in(1).f);
        return;
    case Core::GREATER_EQUAL:
        out(0) = Value::Boolean(isInt ? in(0).i >= in(1).i : in(0).f >= in(1).f);
        return;
    case Core::AND:
        out(0) = Value::Boolean(in(0).AsBool() && in(1).AsBool());
        return;
    case Core::OR:
        out(0) = Value::Boolean(in(0).AsBool() || in(1).AsBool());
        return;
    case Core::NOT:
        out(0) = Value::Boolean(!in(0).AsBool());
        return;
    case Core::SELECT:
        out(0) = in(0).AsBool() ? in(1) : in(2);
        return;
    case Core::TEXT_JOIN:
    {
        std::string s = in(0).Str() + in(1).Str();
        if (s.size() > m_limits.stringLength)
        {
            s.resize(m_limits.stringLength);
        }
        out(0) = Value::Text(std::move(s));
        return;
    }
    case Core::TEXT_FROM:
    {
        out(0) = Value::Text(Format(t, in(0)));
        return;
    }
    case Core::LIST_LENGTH:
        out(0) = Value::Integer(static_cast<std::int32_t>(in(0).Size()));
        return;
    case Core::LIST_GET:
    {
        const Value& l = in(0);
        const std::int32_t k = in(1).i;
        out(0) = k >= 0 && static_cast<std::size_t>(k) < l.Size() ? (*l.list)[static_cast<std::size_t>(k)]
                                                                  : Value::Zero(item);
        return;
    }
    case Core::LIST_CONTAINS:
    {
        const Value& l = in(0);
        bool found = false;
        for (std::size_t k = 0; k < l.Size() && !found; ++k)
        {
            found = Value::Equal(item, (*l.list)[k], in(1));
        }
        out(0) = Value::Boolean(found);
        return;
    }
    case Core::LIST_RANDOM:
    {
        const Value& l = in(0);
        out(0) = l.Size() ? (*l.list)[m_host.Random() % l.Size()] : Value::Zero(item);
        return;
    }
    case Core::VAR_GET:
    {
        const auto v = static_cast<std::size_t>(call.variable);
        if (!call.perTank)
        {
            out(0) = inst.roomVars[v];
            return;
        }
        const auto it = inst.tankVars.find(in(0).TankId());
        out(0) = it == inst.tankVars.end() ? inst.program->initialVariables[v] : it->second[v];
        return;
    }
    case Core::VAR_SET:
    {
        const auto v = static_cast<std::size_t>(call.variable);
        const Value& value = in(1);
        if (!call.perTank)
        {
            inst.roomVars[v] = value;
        }
        else if (const std::uint32_t id = in(0).TankId(); id != 0)
        {
            auto it = inst.tankVars.find(id);
            if (it == inst.tankVars.end())
            {
                it = inst.tankVars.emplace(id, inst.program->initialVariables).first;
            }
            it->second[v] = value;
        }
        out(0) = value;
        return;
    }
    case Core::TIMER_START:
    {
        const std::string& name = in(0).Str();
        const double seconds = std::clamp(static_cast<double>(Fin(in(1).f)), 0.0, 86400.0);
        if (!inst.timers.contains(name) && inst.timers.size() >= m_limits.timers)
        {
            throw std::runtime_error("more than " + std::to_string(m_limits.timers) + " timers");
        }
        Instance::Timer& timer = inst.timers[name];
        timer.due = m_time + seconds;
        timer.interval = std::max(seconds, 1.0 / 60.0);
        timer.repeat = in(2).AsBool();
        timer.sequence = m_sequence++;
        return;
    }
    case Core::TIMER_STOP:
        inst.timers.erase(in(0).Str());
        return;
    case Core::DEBUG_LOG:
        m_host.Log(inst.program->name, in(0).Str());
        return;
    case Core::TANKS_NONE:
        out(0) = Value::Tank(0);
        return;
    }
}

void Runtime::Execute(std::size_t layer, Frame& frame)
{
    Instance& inst = *m_layers[layer];
    const std::shared_ptr<const Program> keep = inst.program; // stays alive however the run ends
    const Program& p = *keep;
    const auto codeSize = static_cast<std::int32_t>(p.code.size());
    for (;;)
    {
        if (frame.pc < 0 || frame.pc >= codeSize)
        {
            Report(layer, -1, frame.what, "jumped outside the program (a compiler bug); stopped");
            return;
        }
        if (const std::int32_t node = p.code[static_cast<std::size_t>(frame.pc)].node;
            m_debugger && node >= 0 && node != frame.node && EnterNode(layer, frame, node))
        {
            m_pausedNow = true; // the frame has moved into m_paused: don't touch it
            return;
        }
        if (++frame.used > m_limits.runInstructions)
        {
            Report(layer, p.code[static_cast<std::size_t>(frame.pc)].node, frame.what,
                   "used more than " + std::to_string(m_limits.runInstructions) +
                       " instructions in one run (a loop that never ends?); stopped");
            return;
        }
        if (++m_tickUsed > m_limits.tickInstructions)
        {
            if (!m_tickExhausted)
            {
                Report(layer, p.code[static_cast<std::size_t>(frame.pc)].node, frame.what,
                       "the room's script budget for this tick (" + std::to_string(m_limits.tickInstructions) +
                           " instructions) is used up; runs stop until the next tick");
            }
            m_tickExhausted = true;
            return;
        }
        const Instr& ins = p.code[static_cast<std::size_t>(frame.pc)];
        ++frame.pc;
        switch (ins.op)
        {
        case Op::EVAL:
            try
            {
                EvalCall(inst, frame, p.calls[static_cast<std::size_t>(ins.a)]);
            }
            catch (const std::exception& e)
            {
                Report(layer, ins.node, frame.what, std::string(e.what()) + "; stopped");
                return;
            }
            break;
        case Op::CONVERT:
            frame.regs[static_cast<std::size_t>(ins.a)] =
                Value::Number(static_cast<float>(frame.regs[static_cast<std::size_t>(ins.b)].i));
            break;
        case Op::JUMP:
            frame.pc = ins.a;
            break;
        case Op::JUMP_IF_FALSE:
            if (!frame.regs[static_cast<std::size_t>(ins.a)].AsBool())
            {
                frame.pc = ins.b;
            }
            break;
        case Op::PUSH_RETURN:
            if (frame.returns.size() >= 1024)
            {
                Report(layer, ins.node, frame.what, "chains nested too deep; stopped");
                return;
            }
            frame.returns.push_back(ins.a);
            break;
        case Op::RETURN:
            if (frame.returns.empty())
            {
                return;
            }
            frame.pc = frame.returns.back();
            frame.returns.pop_back();
            break;
        case Op::COPY:
            frame.regs[static_cast<std::size_t>(ins.a)] = frame.regs[static_cast<std::size_t>(ins.b)];
            break;
        case Op::CALL_FUNCTION:
            if (frame.returns.size() >= 1024)
            {
                Report(layer, ins.node, frame.what, "chains nested too deep; stopped");
                return;
            }
            frame.regs[static_cast<std::size_t>(ins.a)] =
                Value::Integer(static_cast<std::int32_t>(frame.returns.size()));
            frame.returns.push_back(ins.b);
            break;
        case Op::FUNCTION_RETURN:
        {
            // Out of any loops and sequences the function was in, then back to the caller.
            const auto depth = static_cast<std::size_t>(frame.regs[static_cast<std::size_t>(ins.a)].i);
            if (depth >= frame.returns.size())
            {
                Report(layer, ins.node, frame.what, "returned from a function it isn't in (a compiler bug); stopped");
                return;
            }
            frame.pc = frame.returns[depth];
            frame.returns.resize(depth);
            break;
        }
        case Op::FOR_EACH_START:
        {
            const Loop& loop = p.loops[static_cast<std::size_t>(ins.a)];
            frame.regs[static_cast<std::size_t>(loop.list)] = frame.regs[static_cast<std::size_t>(ins.b)];
            frame.regs[static_cast<std::size_t>(loop.counter)] = Value::Integer(-1);
            break;
        }
        case Op::FOR_EACH_NEXT:
        {
            const Loop& loop = p.loops[static_cast<std::size_t>(ins.a)];
            Value& counter = frame.regs[static_cast<std::size_t>(loop.counter)];
            const Value& list = frame.regs[static_cast<std::size_t>(loop.list)];
            ++counter.i;
            if (counter.i < 0 || static_cast<std::size_t>(counter.i) >= list.Size())
            {
                frame.pc = ins.b;
                break;
            }
            frame.regs[static_cast<std::size_t>(loop.item)] = (*list.list)[static_cast<std::size_t>(counter.i)];
            frame.regs[static_cast<std::size_t>(loop.index)] = Value::Integer(counter.i);
            break;
        }
        case Op::DELAY:
        {
            if (inst.pending.size() >= m_limits.pendingDelays)
            {
                Report(layer, ins.node, frame.what,
                       "more than " + std::to_string(m_limits.pendingDelays) + " delays waiting; this one is dropped");
                return;
            }
            const double seconds =
                std::clamp(static_cast<double>(Fin(frame.regs[static_cast<std::size_t>(ins.a)].f)), 0.0, 86400.0);
            Pending pending;
            pending.frame = frame;
            pending.frame.pc = ins.b;
            pending.frame.answer = nullptr; // a delayed hook chain can't answer any more
            pending.frame.answered = nullptr;
            if (pending.frame.what.find("(after a delay)") == std::string::npos)
            {
                pending.frame.what += " (after a delay)";
            }
            pending.wake = m_time + seconds;
            pending.sequence = m_sequence++;
            inst.pending.push_back(std::move(pending));
            return;
        }
        case Op::GATE_ENTER:
            if (!inst.state[static_cast<std::size_t>(ins.a)])
            {
                if (frame.returns.empty())
                {
                    return;
                }
                frame.pc = frame.returns.back();
                frame.returns.pop_back();
            }
            break;
        case Op::GATE_SET:
        {
            auto& s = inst.state[static_cast<std::size_t>(ins.a)];
            s = ins.b == 2 ? !s : static_cast<std::uint8_t>(ins.b);
            if (frame.returns.empty())
            {
                return;
            }
            frame.pc = frame.returns.back();
            frame.returns.pop_back();
            break;
        }
        case Op::ONCE_ENTER:
        {
            auto& s = inst.state[static_cast<std::size_t>(ins.a)];
            if (s)
            {
                if (frame.returns.empty())
                {
                    return;
                }
                frame.pc = frame.returns.back();
                frame.returns.pop_back();
            }
            else
            {
                s = 1;
            }
            break;
        }
        case Op::ONCE_RESET:
            inst.state[static_cast<std::size_t>(ins.a)] = 0;
            if (frame.returns.empty())
            {
                return;
            }
            frame.pc = frame.returns.back();
            frame.returns.pop_back();
            break;
        case Op::HOOK_RETURN:
            if (frame.answer)
            {
                *frame.answer = frame.regs[static_cast<std::size_t>(ins.a)];
                *frame.answered = true;
            }
            return;
        case Op::CALL_PREVIOUS:
            frame.regs[static_cast<std::size_t>(ins.a)] =
                frame.hookName.empty() ? Value{} : HookBelow(layer, frame.hookName, frame.hookArgs);
            if (m_tickExhausted)
            {
                return;
            }
            break;
        }
    }
}

} // namespace tg::script
