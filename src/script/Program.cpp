#include "script/Program.h"

#include <algorithm>
#include <set>
#include <unordered_map>

namespace tg::script
{

int Program::FindVariable(std::string_view n) const
{
    for (std::size_t i = 0; i < variables.size(); ++i)
    {
        if (variables[i].name == n)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

namespace
{

Core CoreFor(const std::string& type)
{
    static const std::unordered_map<std::string, Core> table{
        {"math.add", Core::MATH_ADD},
        {"math.subtract", Core::MATH_SUBTRACT},
        {"math.multiply", Core::MATH_MULTIPLY},
        {"math.divide", Core::MATH_DIVIDE},
        {"math.modulo", Core::MATH_MODULO},
        {"math.negate", Core::MATH_NEGATE},
        {"math.abs", Core::MATH_ABS},
        {"math.min", Core::MATH_MIN},
        {"math.max", Core::MATH_MAX},
        {"math.clamp", Core::MATH_CLAMP},
        {"math.scale", Core::MATH_SCALE},
        {"math.distance", Core::MATH_DISTANCE},
        {"math.random_float", Core::RANDOM_FLOAT},
        {"math.random_int", Core::RANDOM_INT},
        {"math.to_float", Core::TO_FLOAT},
        {"math.round", Core::ROUND},
        {"vec.make", Core::VEC_MAKE},
        {"vec.split", Core::VEC_SPLIT},
        {"compare.equal", Core::EQUAL},
        {"compare.not_equal", Core::NOT_EQUAL},
        {"compare.less", Core::LESS},
        {"compare.less_equal", Core::LESS_EQUAL},
        {"compare.greater", Core::GREATER},
        {"compare.greater_equal", Core::GREATER_EQUAL},
        {"logic.and", Core::AND},
        {"logic.or", Core::OR},
        {"logic.not", Core::NOT},
        {"logic.select", Core::SELECT},
        {"text.join", Core::TEXT_JOIN},
        {"text.from", Core::TEXT_FROM},
        {"list.length", Core::LIST_LENGTH},
        {"list.get", Core::LIST_GET},
        {"list.contains", Core::LIST_CONTAINS},
        {"list.random", Core::LIST_RANDOM},
        {"var.get", Core::VAR_GET},
        {"var.set", Core::VAR_SET},
        {"timer.start", Core::TIMER_START},
        {"timer.stop", Core::TIMER_STOP},
        {"debug.log", Core::DEBUG_LOG},
        {"tanks.none", Core::TANKS_NONE},
    };
    const auto it = table.find(type);
    return it == table.end() ? Core::HOST : it->second;
}

class Compiler
{
public:
    Compiler(const Graph& g, const CompileOptions& options) : m_g(g), m_opt(options)
    {
    }

    CompileResult Run()
    {
        m_p.name = m_g.name;
        m_p.variables = m_g.variables;
        for (const Variable& v : m_g.variables)
        {
            m_p.initialVariables.push_back(Value::FromLiteral(v.type, v.initial));
        }
        for (const Node& n : m_g.nodes)
        {
            m_p.nodeIds.push_back(n.id);
        }

        AllocateOutputs();
        AllocateInputs();
        if (!m_errors.empty())
        {
            return Finish();
        }
        DescribeSlots();
        for (std::size_t i = 0; i < m_g.nodes.size(); ++i)
        {
            const Node& n = m_g.nodes[i];
            if (n.decl->kind == NodeKind::EVENT || n.decl->kind == NodeKind::HOOK)
            {
                EmitEntry(i);
            }
        }
        for (std::size_t i = 0; i < m_g.nodes.size(); ++i)
        {
            const Node& n = m_g.nodes[i];
            if ((n.decl->kind == NodeKind::ACTION || n.decl->kind == NodeKind::FLOW) && !n.owners.empty())
            {
                EmitBlock(i);
            }
        }
        for (const auto& [at, target] : m_fixups)
        {
            Instr& ins = m_p.code[at.first];
            const auto it = m_labels.find(target);
            const std::int32_t pc = it == m_labels.end() ? -1 : it->second;
            (at.second == 0 ? ins.a : ins.b) = pc;
        }
        return Finish();
    }

private:
    const Graph& m_g;
    const CompileOptions& m_opt;
    Program m_p;
    std::vector<Diagnostic> m_errors;
    std::vector<std::vector<std::int32_t>> m_outReg;                            // [node][output pin]
    std::vector<std::vector<std::int32_t>> m_inReg;                             // [node][input pin] (-1 for exec)
    std::vector<std::vector<std::pair<std::int32_t, std::int32_t>>> m_converts; // [node] (dest, source)
    std::vector<std::int32_t> m_callOf;                                         // [node] call index, or -1
    std::vector<std::int32_t> m_stateOf;                                        // [node] gate / do-once state slot
    std::map<std::pair<std::size_t, std::size_t>, std::int32_t> m_labels;       // (node, exec input) -> pc
    std::vector<std::pair<std::pair<std::size_t, int>, std::pair<std::size_t, std::size_t>>> m_fixups;

    CompileResult Finish()
    {
        CompileResult r;
        r.diagnostics = std::move(m_errors);
        if (r.diagnostics.empty())
        {
            r.program = std::move(m_p);
        }
        return r;
    }

    void Error(std::size_t node, const std::string& pin, const std::string& message)
    {
        m_errors.push_back({Diagnostic::Severity::FAILURE, m_g.nodes[node].id, pin, message});
    }

    std::int32_t NewRegister(Value initial = {})
    {
        m_p.registers.push_back(std::move(initial));
        return static_cast<std::int32_t>(m_p.registers.size() - 1);
    }

    std::int32_t Emit(Op op, std::int32_t a = 0, std::int32_t b = 0, std::int32_t node = -1)
    {
        m_p.code.push_back({op, a, b, node});
        return static_cast<std::int32_t>(m_p.code.size() - 1);
    }

    std::int32_t Pc() const
    {
        return static_cast<std::int32_t>(m_p.code.size());
    }

    void AllocateOutputs()
    {
        m_outReg.resize(m_g.nodes.size());
        m_callOf.assign(m_g.nodes.size(), -1);
        m_stateOf.assign(m_g.nodes.size(), -1);
        for (std::size_t i = 0; i < m_g.nodes.size(); ++i)
        {
            const Node& n = m_g.nodes[i];
            for (std::size_t p = 0; p < n.decl->outputs.size(); ++p)
            {
                m_outReg[i].push_back(n.decl->outputs[p].type.IsExec() ? -1
                                                                       : NewRegister(Value::Zero(n.OutputType(p))));
            }
        }
    }

    void DescribeSlots()
    {
        m_p.nodes.resize(m_g.nodes.size());
        for (std::size_t i = 0; i < m_g.nodes.size(); ++i)
        {
            const Node& n = m_g.nodes[i];
            NodeSlots& s = m_p.nodes[i];
            s.type = n.decl->type;
            s.pure = n.decl->kind == NodeKind::PURE_VALUE;
            for (std::size_t p = 0; p < n.decl->inputs.size(); ++p)
            {
                if (!n.decl->inputs[p].type.IsExec())
                {
                    s.inputs.push_back({n.decl->inputs[p].name, n.InputType(p), m_inReg[i][p]});
                }
            }
            for (std::size_t p = 0; p < n.decl->outputs.size(); ++p)
            {
                if (!n.decl->outputs[p].type.IsExec())
                {
                    s.outputs.push_back({n.decl->outputs[p].name, n.OutputType(p), m_outReg[i][p]});
                }
            }
        }
    }

    Value ConstantFor(std::size_t node, std::size_t pin)
    {
        const Node& n = m_g.nodes[node];
        const PinDecl& p = n.decl->inputs[pin];
        const ValueType type = n.InputType(pin);
        Json literal;
        if (n.literals.contains(p.name))
        {
            literal = n.literals[p.name];
        }
        else if (!p.defaultValue.is_null())
        {
            literal = p.defaultValue;
        }
        else
        {
            return Value::Zero(type);
        }
        if (type.base == BaseType::ENTITY)
        {
            const auto id = Guid::Parse(literal.get<std::string>());
            const auto index = id && m_opt.entityIndex ? m_opt.entityIndex(*id) : std::nullopt;
            if (!index)
            {
                Error(node, p.name,
                      m_opt.entityIndex ? "no entity " + literal.get<std::string>() + " in the map"
                                        : "entity ids need a map to compile against");
                return Value::Entity(-1);
            }
            return Value::Entity(*index);
        }
        if (type.base == BaseType::FLOAT && literal.is_number_integer())
        {
            return Value::Number(static_cast<float>(literal.get<double>()));
        }
        return Value::FromLiteral(type, literal);
    }

    void AllocateInputs()
    {
        m_inReg.resize(m_g.nodes.size());
        m_converts.resize(m_g.nodes.size());
        for (std::size_t i = 0; i < m_g.nodes.size(); ++i)
        {
            const Node& n = m_g.nodes[i];
            for (std::size_t p = 0; p < n.decl->inputs.size(); ++p)
            {
                if (n.decl->inputs[p].type.IsExec())
                {
                    m_inReg[i].push_back(-1);
                    continue;
                }
                const int link = m_g.LinkInto(i, p);
                if (link < 0)
                {
                    m_inReg[i].push_back(NewRegister(ConstantFor(i, p)));
                    continue;
                }
                const Link& l = m_g.links[static_cast<std::size_t>(link)];
                const std::int32_t source = m_outReg[l.from.node][l.from.pin];
                const ValueType from = m_g.nodes[l.from.node].OutputType(l.from.pin);
                const ValueType to = n.InputType(p);
                if (from.base == BaseType::INT && to.base == BaseType::FLOAT && !from.list)
                {
                    const std::int32_t temp = NewRegister();
                    m_converts[i].push_back({temp, source});
                    m_inReg[i].push_back(temp);
                }
                else
                {
                    m_inReg[i].push_back(source); // the same type, or int <-> team (both ints)
                }
            }
            if (n.decl->type == "flow.gate" &&
                m_g.LinkInto(i, static_cast<std::size_t>(n.decl->InputIndex("start_open"))) >= 0)
            {
                Error(i, "start_open", "must be a value in \"inputs\", not a link");
            }
            MakeCall(i);
        }
    }

    void MakeCall(std::size_t i)
    {
        const Node& n = m_g.nodes[i];
        const NodeKind kind = n.decl->kind;
        if (kind == NodeKind::EVENT || kind == NodeKind::HOOK || kind == NodeKind::FLOW ||
            n.decl->special == NodeSpecial::HOOK_RETURN || n.decl->special == NodeSpecial::CALL_PREVIOUS)
        {
            return;
        }
        Call c;
        c.core = CoreFor(n.type);
        c.decl = n.decl;
        c.t = n.wildcard.value_or(ValueType{});
        c.variable = n.variableIndex;
        c.perTank = n.variableIndex >= 0 &&
                    m_g.variables[static_cast<std::size_t>(n.variableIndex)].scope == VariableScope::TANK;
        c.node = static_cast<std::int32_t>(i);
        for (std::size_t p = 0; p < n.decl->inputs.size(); ++p)
        {
            if (n.decl->inputs[p].type.IsExec())
            {
                continue;
            }
            if (c.in.size() < 32 && (m_g.LinkInto(i, p) >= 0 || n.literals.contains(n.decl->inputs[p].name)))
            {
                c.given |= 1u << c.in.size();
            }
            c.in.push_back(m_inReg[i][p]);
        }
        for (std::size_t p = 0; p < n.decl->outputs.size(); ++p)
        {
            if (!n.decl->outputs[p].type.IsExec())
            {
                c.out.push_back(m_outReg[i][p]);
            }
        }
        m_callOf[i] = static_cast<std::int32_t>(m_p.calls.size());
        m_p.calls.push_back(std::move(c));
    }

    // Works out the pure nodes an exec node's inputs need, deepest first.
    void EmitPure(std::size_t node)
    {
        std::set<std::size_t> done;
        std::function<void(std::size_t)> need = [&](std::size_t n)
        {
            for (std::size_t p = 0; p < m_g.nodes[n].decl->inputs.size(); ++p)
            {
                const int link = m_g.LinkInto(n, p);
                if (link < 0)
                {
                    continue;
                }
                const std::size_t src = m_g.links[static_cast<std::size_t>(link)].from.node;
                if (m_g.nodes[src].decl->kind != NodeKind::PURE_VALUE || done.contains(src))
                {
                    continue;
                }
                done.insert(src);
                need(src);
                for (const auto& [dst, from] : m_converts[src])
                {
                    Emit(Op::CONVERT, dst, from, static_cast<std::int32_t>(src));
                }
                Emit(Op::EVAL, m_callOf[src], 0, static_cast<std::int32_t>(src));
            }
        };
        need(node);
        for (const auto& [dst, from] : m_converts[node])
        {
            Emit(Op::CONVERT, dst, from, static_cast<std::int32_t>(node));
        }
    }

    // Jump to what an exec output leads to (or return), patched later.
    void EmitContinue(std::size_t node, std::string_view output)
    {
        const int pin = m_g.nodes[node].decl->OutputIndex(output);
        const auto links = m_g.LinksFrom(node, static_cast<std::size_t>(pin));
        if (links.empty())
        {
            Emit(Op::RETURN, 0, 0, static_cast<std::int32_t>(node));
            return;
        }
        const Link& l = m_g.links[links[0]];
        const std::int32_t at = Emit(Op::JUMP, 0, 0, static_cast<std::int32_t>(node));
        m_fixups.push_back({{static_cast<std::size_t>(at), 0}, {l.to.node, l.to.pin}});
    }

    bool Connected(std::size_t node, std::string_view output) const
    {
        const int pin = m_g.nodes[node].decl->OutputIndex(output);
        return !m_g.LinksFrom(node, static_cast<std::size_t>(pin)).empty();
    }

    void Label(std::size_t node, std::string_view input)
    {
        m_labels[{node, static_cast<std::size_t>(m_g.nodes[node].decl->InputIndex(input))}] = Pc();
    }

    void EmitEntry(std::size_t i)
    {
        const Node& n = m_g.nodes[i];
        if (!Connected(i, "then"))
        {
            return;
        }
        Entry e;
        e.pc = Pc();
        e.node = static_cast<std::int32_t>(i);
        for (std::size_t p = 1; p < n.decl->outputs.size(); ++p)
        {
            e.args.push_back(m_outReg[i][p]);
        }
        EmitContinue(i, "then");
        if (n.decl->kind == NodeKind::HOOK)
        {
            m_p.hooks[n.type] = std::move(e);
        }
        else
        {
            m_p.events[n.type].push_back(std::move(e));
        }
    }

    std::int32_t StateSlot(std::size_t i, bool initial)
    {
        if (m_stateOf[i] < 0)
        {
            m_stateOf[i] = static_cast<std::int32_t>(m_p.stateInitial.size());
            m_p.stateInitial.push_back(initial);
        }
        return m_stateOf[i];
    }

    void EmitBlock(std::size_t i)
    {
        const Node& n = m_g.nodes[i];
        const auto node = static_cast<std::int32_t>(i);
        const std::string& type = n.type;
        if (type == "flow.branch")
        {
            Label(i, "exec");
            EmitPure(i);
            const std::int32_t test = Emit(Op::JUMP_IF_FALSE, m_inReg[i][1], 0, node);
            EmitContinue(i, "true");
            m_p.code[static_cast<std::size_t>(test)].b = Pc();
            EmitContinue(i, "false");
        }
        else if (type == "flow.sequence")
        {
            Label(i, "exec");
            std::vector<std::string> outs;
            for (int k = 1; k <= 6; ++k)
            {
                if (Connected(i, "then" + std::to_string(k)))
                {
                    outs.push_back("then" + std::to_string(k));
                }
            }
            if (outs.empty())
            {
                Emit(Op::RETURN, 0, 0, node);
            }
            for (std::size_t k = 0; k < outs.size(); ++k)
            {
                if (k + 1 < outs.size())
                {
                    Emit(Op::PUSH_RETURN, Pc() + 2, 0, node);
                }
                EmitContinue(i, outs[k]);
            }
        }
        else if (type == "flow.for_each")
        {
            Label(i, "exec");
            EmitPure(i);
            Loop loop;
            loop.list = NewRegister();
            loop.counter = NewRegister();
            loop.item = m_outReg[i][static_cast<std::size_t>(n.decl->OutputIndex("item"))];
            loop.index = m_outReg[i][static_cast<std::size_t>(n.decl->OutputIndex("index"))];
            loop.itemType = n.wildcard.value_or(ValueType{});
            const auto index = static_cast<std::int32_t>(m_p.loops.size());
            m_p.loops.push_back(loop);
            Emit(Op::FOR_EACH_START, index, m_inReg[i][1], node);
            const std::int32_t next = Emit(Op::FOR_EACH_NEXT, index, 0, node);
            if (Connected(i, "body"))
            {
                Emit(Op::PUSH_RETURN, next, 0, node);
                EmitContinue(i, "body");
            }
            else
            {
                Emit(Op::JUMP, next, 0, node);
            }
            m_p.code[static_cast<std::size_t>(next)].b = Pc();
            EmitContinue(i, "completed");
        }
        else if (type == "flow.delay")
        {
            Label(i, "exec");
            EmitPure(i);
            const std::int32_t at = Emit(Op::DELAY, m_inReg[i][1], 0, node);
            m_p.code[static_cast<std::size_t>(at)].b = Pc();
            EmitContinue(i, "then");
        }
        else if (type == "flow.gate")
        {
            const std::size_t startPin = static_cast<std::size_t>(n.decl->InputIndex("start_open"));
            const bool open = m_p.registers[static_cast<std::size_t>(m_inReg[i][startPin])].AsBool();
            const std::int32_t slot = StateSlot(i, open);
            Label(i, "enter");
            Emit(Op::GATE_ENTER, slot, 0, node);
            EmitContinue(i, "exit");
            Label(i, "open");
            Emit(Op::GATE_SET, slot, 1, node);
            Label(i, "close");
            Emit(Op::GATE_SET, slot, 0, node);
            Label(i, "toggle");
            Emit(Op::GATE_SET, slot, 2, node);
        }
        else if (type == "flow.do_once")
        {
            const std::int32_t slot = StateSlot(i, false);
            Label(i, "exec");
            Emit(Op::ONCE_ENTER, slot, 0, node);
            EmitContinue(i, "then");
            Label(i, "reset");
            Emit(Op::ONCE_RESET, slot, 0, node);
        }
        else if (n.decl->special == NodeSpecial::HOOK_RETURN)
        {
            Label(i, "exec");
            EmitPure(i);
            Emit(Op::HOOK_RETURN, m_inReg[i][1], 0, node);
        }
        else if (n.decl->special == NodeSpecial::CALL_PREVIOUS)
        {
            Label(i, "exec");
            Emit(Op::CALL_PREVIOUS, m_outReg[i][1], 0, node);
            EmitContinue(i, "then");
        }
        else
        {
            Label(i, "exec");
            EmitPure(i);
            Emit(Op::EVAL, m_callOf[i], 0, node);
            EmitContinue(i, "then");
        }
    }
};

} // namespace

CompileResult Compile(const CheckResult& checked, const CompileOptions& options)
{
    if (!checked.Ok())
    {
        CompileResult r;
        r.diagnostics = checked.diagnostics;
        return r;
    }
    return Compiler(checked.graph, options).Run();
}

CompileResult CompileFile(const std::filesystem::path& file, const CompileOptions& options, const CheckOptions& check)
{
    CompileResult r = Compile(LoadGraphFile(file, check), options);
    if (r.program)
    {
        r.program->source = file;
    }
    return r;
}

} // namespace tg::script
