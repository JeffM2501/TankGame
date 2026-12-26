#include "script/Debugger.h"

#include <algorithm>

namespace tg::script
{

DebugSession::DebugSession(std::function<std::string(ValueType, const Value&)> format) : m_format(std::move(format))
{
}

void DebugSession::SetLayers(std::vector<std::string> keys)
{
    m_layerKeys = std::move(keys);
    m_resolved.clear();
    m_seen.clear();
    m_stop.reset();
}

void DebugSession::SetBreakpoints(const std::string& script, std::set<std::string> nodes)
{
    if (nodes.empty())
    {
        m_breakpoints.erase(script);
    }
    else
    {
        m_breakpoints[script] = std::move(nodes);
    }
    m_resolved.clear();
}

void DebugSession::RunCommand(Command command)
{
    const bool paused = m_stop.has_value();
    switch (command)
    {
    case Command::CONTINUE:
        m_mode = Mode::RUN;
        break;
    case Command::STEP:
    case Command::PAUSE:
        m_mode = Mode::STEP;
        break;
    case Command::STEP_OVER:
        m_mode = paused ? Mode::STEP_OVER : Mode::STEP;
        m_stepRun = m_stopRun;
        m_stepDepth = m_stopDepth;
        break;
    }
    if (paused && command != Command::PAUSE)
    {
        m_resume = true;
    }
}

bool DebugSession::IsBreakpoint(const NodeVisit& visit)
{
    if (m_breakpoints.empty() || visit.layer >= m_layerKeys.size())
    {
        return false;
    }
    const auto key = std::make_pair(visit.layer, visit.program);
    auto it = m_resolved.find(key);
    if (it == m_resolved.end())
    {
        std::set<std::int32_t> nodes;
        if (const auto bp = m_breakpoints.find(m_layerKeys[visit.layer]); bp != m_breakpoints.end())
        {
            for (std::size_t n = 0; n < visit.program->nodeIds.size(); ++n)
            {
                if (bp->second.contains(visit.program->nodeIds[n]))
                {
                    nodes.insert(static_cast<std::int32_t>(n));
                }
            }
        }
        it = m_resolved.emplace(key, std::move(nodes)).first;
    }
    return it->second.contains(visit.node);
}

bool DebugSession::OnBeforeNode(const NodeVisit& visit)
{
    const bool breakpoint = IsBreakpoint(visit);
    if (breakpoint && !visit.canPause)
    {
        const std::string& id = visit.program->nodeIds[static_cast<std::size_t>(visit.node)];
        std::string note = "breakpoint '" + id + "' ran in " + std::string(visit.what) +
                           " without pausing (a hook, or a run started by another, can't wait)";
        if (m_notes.size() < MAX_NOTES && std::find(m_notes.begin(), m_notes.end(), note) == m_notes.end())
        {
            m_notes.push_back(std::move(note));
        }
    }
    bool stop = breakpoint;
    if (m_mode == Mode::STEP)
    {
        stop = true;
    }
    else if (m_mode == Mode::STEP_OVER)
    {
        const NodeSlots* slots = static_cast<std::size_t>(visit.node) < visit.program->nodes.size()
                                     ? &visit.program->nodes[static_cast<std::size_t>(visit.node)]
                                     : nullptr;
        stop = stop || visit.run != m_stepRun || (visit.depth <= m_stepDepth && !(slots && slots->pure));
    }
    if (!stop || !visit.canPause)
    {
        return false;
    }
    m_stopBreakpoint = breakpoint;
    return true;
}

void DebugSession::OnPaused(const NodeVisit& at)
{
    Stop s;
    s.layer = at.layer;
    s.node = at.program->nodeIds[static_cast<std::size_t>(at.node)];
    s.what = std::string(at.what);
    s.breakpoint = m_stopBreakpoint;
    if (static_cast<std::size_t>(at.node) < at.program->nodes.size())
    {
        for (const PinSlot& slot : at.program->nodes[static_cast<std::size_t>(at.node)].inputs)
        {
            if (slot.reg >= 0 && static_cast<std::size_t>(slot.reg) < at.regs->size())
            {
                s.inputs.push_back({slot.pin, Text(slot, (*at.regs)[static_cast<std::size_t>(slot.reg)])});
            }
        }
    }
    m_stop = std::move(s);
    ++m_stopCount;
    m_stopRun = at.run;
    m_stopDepth = at.depth;
    m_mode = Mode::RUN;
    m_resume = false;
}

bool DebugSession::ShouldResume()
{
    if (!m_resume)
    {
        return false;
    }
    m_resume = false;
    m_stop.reset();
    return true;
}

void DebugSession::OnAfterNode(const NodeVisit& visit)
{
    if (!m_tracing || static_cast<std::size_t>(visit.node) >= visit.program->nodes.size())
    {
        return;
    }
    Seen& s = m_seen[{visit.layer, visit.node}];
    ++s.count;
    s.program = visit.program;
    const NodeSlots& slots = visit.program->nodes[static_cast<std::size_t>(visit.node)];
    const auto copy = [&](const std::vector<PinSlot>& from, std::vector<Value>& to)
    {
        to.resize(from.size());
        for (std::size_t k = 0; k < from.size(); ++k)
        {
            to[k] = from[k].reg >= 0 && static_cast<std::size_t>(from[k].reg) < visit.regs->size()
                        ? (*visit.regs)[static_cast<std::size_t>(from[k].reg)]
                        : Value{};
        }
    };
    copy(slots.inputs, s.inputs);
    copy(slots.outputs, s.outputs);
}

std::string DebugSession::Text(const PinSlot& slot, const Value& value) const
{
    std::string s = m_format ? m_format(slot.type, value) : std::string();
    if (s.size() > MAX_TEXT)
    {
        s.resize(MAX_TEXT - 3);
        s += "...";
    }
    return s;
}

DebugSession::Trace DebugSession::TakeTrace(std::size_t cap)
{
    Trace t;
    for (const auto& [key, seen] : m_seen)
    {
        if (t.nodes.size() >= cap)
        {
            ++t.dropped;
            continue;
        }
        const auto node = static_cast<std::size_t>(key.second);
        if (node >= seen.program->nodes.size())
        {
            continue;
        }
        const NodeSlots& slots = seen.program->nodes[node];
        NodeTrace n;
        n.layer = key.first;
        n.node = seen.program->nodeIds[node];
        n.count = seen.count;
        for (std::size_t k = 0; k < slots.inputs.size() && k < seen.inputs.size(); ++k)
        {
            n.inputs.push_back({slots.inputs[k].pin, Text(slots.inputs[k], seen.inputs[k])});
        }
        for (std::size_t k = 0; k < slots.outputs.size() && k < seen.outputs.size(); ++k)
        {
            n.outputs.push_back({slots.outputs[k].pin, Text(slots.outputs[k], seen.outputs[k])});
        }
        t.nodes.push_back(std::move(n));
    }
    m_seen.clear();
    return t;
}

} // namespace tg::script
