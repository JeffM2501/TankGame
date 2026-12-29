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

// A script's graph with every function call's nodes copied in.
struct Flat
{
    // Where a node came from.
    struct Origin
    {
        const Function* function = nullptr; // whose graph it was in; none: the script's own
        std::string id;                     // its id there
        int call = -1;                      // in a function: the node that calls it
    };
    Graph graph;
    std::vector<Origin> origins;    // [node]
    std::vector<int> entries;       // [node] a call's function.entry, or -1
    std::vector<int> pureReturns;   // [node] a pure call's function.return, or -1
};

class Expander
{
public:
    explicit Expander(const Graph& script) : m_script(script)
    {
    }

    // How big the script gets, stopping at `most` (calls can double it many times over).
    std::size_t Nodes(std::size_t most)
    {
        return Size(most, &Graph::nodes);
    }
    std::size_t Links(std::size_t most)
    {
        return Size(most, &Graph::links);
    }

    Flat Run()
    {
        m_flat.graph.name = m_script.name;
        m_flat.graph.variables = m_script.variables;
        Copy(m_script, nullptr, -1, true);
        return std::move(m_flat);
    }

private:
    const Graph& m_script;
    Flat m_flat;

    const Function& Callee(const Node& call) const
    {
        return *m_script.functions[static_cast<std::size_t>(m_script.FindFunction(call.function))];
    }

    template <typename T> std::size_t Size(std::size_t most, std::vector<T> Graph::*items) const
    {
        std::map<const Graph*, std::size_t> known;
        std::function<std::size_t(const Graph&)> size = [&](const Graph& g)
        {
            if (const auto it = known.find(&g); it != known.end())
            {
                return it->second;
            }
            std::size_t total = std::min(most, (g.*items).size());
            for (const Node& n : g.nodes)
            {
                if (n.decl->special == NodeSpecial::FUNCTION_CALL)
                {
                    total = std::min(most, total + size(Callee(n).body));
                }
            }
            known[&g] = total;
            return total;
        };
        return size(m_script);
    }

    // `reached`: whether anything runs (or uses) the call.
    void Copy(const Graph& g, const Function* function, int call, bool reached)
    {
        const std::size_t base = m_flat.graph.nodes.size();
        const std::string prefix =
            call < 0 ? std::string() : m_flat.graph.nodes[static_cast<std::size_t>(call)].id + "/";
        for (const Node& n : g.nodes)
        {
            const int index = static_cast<int>(m_flat.graph.nodes.size());
            m_flat.origins.push_back({function, n.id, call});
            m_flat.entries.push_back(-1);
            m_flat.pureReturns.push_back(-1);
            if (n.decl->special == NodeSpecial::FUNCTION_ENTRY)
            {
                m_flat.entries[static_cast<std::size_t>(call)] = index;
            }
            else if (n.decl->special == NodeSpecial::FUNCTION_RETURN && function->pure)
            {
                m_flat.pureReturns[static_cast<std::size_t>(call)] = index;
            }
            Node copy = n;
            copy.id = prefix + n.id;
            copy.extra = nullptr;
            if (!reached)
            {
                copy.owners.clear();
            }
            m_flat.graph.nodes.push_back(std::move(copy));
        }
        for (Link l : g.links)
        {
            l.from.node += base;
            l.to.node += base;
            m_flat.graph.links.push_back(l);
        }
        for (std::size_t i = 0; i < g.nodes.size(); ++i)
        {
            if (g.nodes[i].decl->special == NodeSpecial::FUNCTION_CALL)
            {
                const Function& f = Callee(g.nodes[i]);
                Copy(f.body, &f, static_cast<int>(base + i), !m_flat.graph.nodes[base + i].owners.empty());
            }
        }
    }
};

class Compiler
{
public:
    Compiler(const Flat& flat, const CompileOptions& options) : m_flat(flat), m_g(flat.graph), m_opt(options)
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
        for (const Flat::Origin& o : m_flat.origins)
        {
            m_p.origins.push_back({o.function ? o.function->name : std::string(), o.id, o.call,
                                   o.function ? o.function->import : std::string()});
        }

        IndexLinks();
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
            if ((n.decl->kind == NodeKind::EVENT || n.decl->kind == NodeKind::HOOK) &&
                n.decl->special != NodeSpecial::FUNCTION_ENTRY)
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
        if (m_p.registers.size() > m_opt.maxRegisters)
        {
            m_errors.push_back({Diagnostic::Severity::FAILURE,
                                {},
                                {},
                                "holds " + std::to_string(m_p.registers.size()) +
                                    " values with its function calls copied in (at most " +
                                    std::to_string(m_opt.maxRegisters) + ")"});
        }
        return Finish();
    }

private:
    const Flat& m_flat;
    const Graph& m_g; // m_flat's
    const CompileOptions& m_opt;
    Program m_p;
    std::vector<Diagnostic> m_errors;
    std::vector<std::vector<int>> m_linkInto; // [node][input pin] the link into it, or -1
    std::vector<std::vector<int>> m_linkFrom; // [node][output pin] the first link out of it, or -1
    std::map<std::pair<int, int>, std::int32_t> m_locals; // (call node, variable) -> register
    std::map<std::pair<const Function*, int>, std::int32_t> m_localStarts; // -> register with its starting value
    std::map<std::pair<BaseType, bool>, std::int32_t> m_zeros;             // type -> register with its zero
    std::vector<std::vector<std::int32_t>> m_outReg;                            // [node][output pin]
    std::vector<std::vector<std::int32_t>> m_inReg;                             // [node][input pin] (-1 for exec)
    std::vector<std::vector<std::pair<std::int32_t, std::int32_t>>> m_converts; // [node] (dest, source)
    std::vector<std::int32_t> m_callOf;                                         // [node] call index, or -1
    std::vector<std::int32_t> m_stateOf;                                        // [node] gate / do-once state slot
    std::map<std::size_t, std::int32_t> m_depthOf; // an action call -> the register for its depth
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
        const Flat::Origin& o = m_flat.origins[node];
        const std::string function = o.function ? o.function->name : std::string();
        for (const Diagnostic& d : m_errors)
        {
            if (d.node == o.id && d.pin == pin && d.function == function && d.message == message)
            {
                return; // the same node in another call's copy
            }
        }
        m_errors.push_back({Diagnostic::Severity::FAILURE, o.id, pin, message, function});
    }

    void IndexLinks()
    {
        for (const Node& n : m_g.nodes)
        {
            m_linkInto.emplace_back(n.decl->inputs.size(), -1);
            m_linkFrom.emplace_back(n.decl->outputs.size(), -1);
        }
        for (std::size_t i = 0; i < m_g.links.size(); ++i)
        {
            const Link& l = m_g.links[i];
            m_linkInto[l.to.node][l.to.pin] = static_cast<int>(i);
            if (int& from = m_linkFrom[l.from.node][l.from.pin]; from < 0)
            {
                from = static_cast<int>(i);
            }
        }
    }

    // --- Function calls -----------------------------------------------------

    // Whether a node reads or writes a local of the function it is in.
    bool UsesLocal(std::size_t node) const
    {
        return m_g.nodes[node].variableIndex >= static_cast<int>(m_g.variables.size());
    }

    // The register of the local a node uses, in its call's copy of the function.
    std::int32_t LocalRegister(std::size_t node)
    {
        const Flat::Origin& o = m_flat.origins[node];
        const int variable = m_g.nodes[node].variableIndex;
        const auto [it, added] = m_locals.try_emplace({o.call, variable}, -1);
        if (added)
        {
            const auto [start, first] = m_localStarts.try_emplace({o.function, variable}, -1);
            if (first)
            {
                const Variable& v = o.function->body.variables[static_cast<std::size_t>(variable)];
                start->second = NewRegister(Value::FromLiteral(v.type, v.initial));
            }
            it->second = NewRegister(m_p.registers[static_cast<std::size_t>(start->second)]);
        }
        return it->second;
    }

    std::int32_t ZeroRegister(ValueType type)
    {
        const auto [it, added] = m_zeros.try_emplace({type.base, type.list}, -1);
        if (added)
        {
            it->second = NewRegister(Value::Zero(type));
        }
        return it->second;
    }

    // Copies a call's inputs to its function's entry. The entry's outputs are
    // the function's inputs in order, as the call's inputs are (each after an
    // exec pin, for an action).
    void EmitArguments(std::size_t call)
    {
        const int entry = m_flat.entries[call];
        if (entry < 0)
        {
            return; // a pure function that ignores its inputs
        }
        for (std::size_t p = 0; p < m_inReg[call].size(); ++p)
        {
            if (m_inReg[call][p] >= 0)
            {
                Emit(Op::COPY, m_outReg[static_cast<std::size_t>(entry)][p], m_inReg[call][p],
                     static_cast<std::int32_t>(call));
            }
        }
    }

    // Copies a function.return's inputs to its call's outputs (in the same order).
    void EmitResults(std::size_t result)
    {
        const auto call = static_cast<std::size_t>(m_flat.origins[result].call);
        for (std::size_t p = 0; p < m_inReg[result].size(); ++p)
        {
            if (m_inReg[result][p] >= 0)
            {
                Emit(Op::COPY, m_outReg[call][p], m_inReg[result][p], static_cast<std::int32_t>(result));
            }
        }
    }

    void EmitCall(std::size_t i)
    {
        const auto node = static_cast<std::int32_t>(i);
        EmitPure(i);
        EmitArguments(i);
        for (auto it = m_locals.lower_bound({static_cast<int>(i), 0});
             it != m_locals.end() && it->first.first == static_cast<int>(i); ++it)
        {
            const Function* f = m_flat.origins[static_cast<std::size_t>(m_flat.entries[i])].function;
            Emit(Op::COPY, it->second, m_localStarts.at({f, it->first.second}), node);
        }
        for (std::size_t p = 0; p < m_outReg[i].size(); ++p)
        {
            if (m_outReg[i][p] >= 0)
            {
                Emit(Op::COPY, m_outReg[i][p], ZeroRegister(m_g.nodes[i].OutputType(p)), node);
            }
        }
        const std::int32_t at = Emit(Op::CALL_FUNCTION, m_depthOf.at(i), 0, node);
        EmitContinue(static_cast<std::size_t>(m_flat.entries[i]), "then");
        m_p.code[static_cast<std::size_t>(at)].b = m_p.nodes[i].resume = Pc();
        EmitContinue(i, "then");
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
            if (n.decl->special == NodeSpecial::FUNCTION_CALL && n.decl->kind == NodeKind::ACTION)
            {
                m_depthOf[i] = NewRegister();
            }
            if (UsesLocal(i))
            {
                (void)LocalRegister(i); // every one is known before any call is emitted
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
            s.entry = m_flat.entries[i];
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
                const int link = m_linkInto[i][p];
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
                m_linkInto[i][static_cast<std::size_t>(n.decl->InputIndex("start_open"))] >= 0)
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
            n.decl->special == NodeSpecial::HOOK_RETURN || n.decl->special == NodeSpecial::CALL_PREVIOUS ||
            n.decl->special == NodeSpecial::FUNCTION_ENTRY || n.decl->special == NodeSpecial::FUNCTION_RETURN ||
            n.decl->special == NodeSpecial::FUNCTION_CALL || UsesLocal(i))
        {
            return; // they have code of their own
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
            if (c.in.size() < 32 && (m_linkInto[i][p] >= 0 || n.literals.contains(n.decl->inputs[p].name)))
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

    void EmitConverts(std::size_t node)
    {
        for (const auto& [dst, from] : m_converts[node])
        {
            Emit(Op::CONVERT, dst, from, static_cast<std::int32_t>(node));
        }
    }

    // Runs one node whose inputs are ready: a call's core, or a local's read or write.
    void EmitEval(std::size_t node)
    {
        const auto at = static_cast<std::int32_t>(node);
        if (!UsesLocal(node))
        {
            Emit(Op::EVAL, m_callOf[node], 0, at);
            return;
        }
        const NodeDecl& d = *m_g.nodes[node].decl;
        const std::int32_t local = LocalRegister(node);
        const std::int32_t value = m_outReg[node][static_cast<std::size_t>(d.OutputIndex("value"))];
        if (d.special == NodeSpecial::VARIABLE_SET)
        {
            Emit(Op::COPY, local, m_inReg[node][static_cast<std::size_t>(d.InputIndex("value"))], at);
        }
        Emit(Op::COPY, value, local, at);
    }

    // Works out the pure nodes an exec node's inputs need, deepest first. A
    // stack rather than recursion: copied-in functions can make long chains.
    void EmitPure(std::size_t node)
    {
        enum class Do : std::uint8_t
        {
            INPUTS, // work out what feeds a node
            VALUE,  // work out a pure node, unless done
            FINISH, // its inputs are ready: run it
            RESULT  // a pure call's function is worked out: copy its outputs
        };
        std::vector<std::pair<Do, std::size_t>> todo{{Do::INPUTS, node}};
        std::set<std::size_t> done;
        while (!todo.empty())
        {
            const auto [what, n] = todo.back();
            todo.pop_back();
            switch (what)
            {
            case Do::INPUTS:
                for (std::size_t p = m_linkInto[n].size(); p-- > 0;) // the first is done first
                {
                    if (const int link = m_linkInto[n][p]; link >= 0)
                    {
                        todo.push_back({Do::VALUE, m_g.links[static_cast<std::size_t>(link)].from.node});
                    }
                }
                break;
            case Do::VALUE:
                // A function's entry has its values already (EmitArguments).
                if (m_g.nodes[n].decl->kind == NodeKind::PURE_VALUE &&
                    m_g.nodes[n].decl->special != NodeSpecial::FUNCTION_ENTRY && done.insert(n).second)
                {
                    todo.push_back({Do::FINISH, n});
                    todo.push_back({Do::INPUTS, n});
                }
                break;
            case Do::FINISH:
                EmitConverts(n);
                if (m_g.nodes[n].decl->special == NodeSpecial::FUNCTION_CALL)
                {
                    const std::int32_t before = Pc();
                    EmitArguments(n);
                    if (Pc() == before)
                    { // nothing to copy: still a place for the debugger to see the call
                        const std::int32_t out = m_outReg[n].front();
                        Emit(Op::COPY, out, out, static_cast<std::int32_t>(n));
                    }
                    const auto result = static_cast<std::size_t>(m_flat.pureReturns[n]);
                    todo.push_back({Do::RESULT, result});
                    todo.push_back({Do::INPUTS, result});
                }
                else
                {
                    EmitEval(n);
                }
                break;
            case Do::RESULT:
                EmitConverts(n);
                EmitResults(n);
                break;
            }
        }
        EmitConverts(node);
    }

    // Jump to what an exec output leads to (or return), patched later.
    void EmitContinue(std::size_t node, std::string_view output)
    {
        const int link = m_linkFrom[node][static_cast<std::size_t>(m_g.nodes[node].decl->OutputIndex(output))];
        if (link < 0)
        {
            Emit(Op::RETURN, 0, 0, static_cast<std::int32_t>(node));
            return;
        }
        const Link& l = m_g.links[static_cast<std::size_t>(link)];
        const std::int32_t at = Emit(Op::JUMP, 0, 0, static_cast<std::int32_t>(node));
        m_fixups.push_back({{static_cast<std::size_t>(at), 0}, {l.to.node, l.to.pin}});
    }

    bool Connected(std::size_t node, std::string_view output) const
    {
        return m_linkFrom[node][static_cast<std::size_t>(m_g.nodes[node].decl->OutputIndex(output))] >= 0;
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
        else if (n.decl->special == NodeSpecial::FUNCTION_CALL)
        {
            Label(i, "exec");
            EmitCall(i);
        }
        else if (n.decl->special == NodeSpecial::FUNCTION_RETURN)
        {
            Label(i, "exec");
            EmitPure(i);
            EmitResults(i);
            Emit(Op::FUNCTION_RETURN, m_depthOf.at(static_cast<std::size_t>(m_flat.origins[i].call)), 0, node);
        }
        else
        {
            Label(i, "exec");
            EmitPure(i);
            EmitEval(i);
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
    if (checked.graph.library)
    {
        CompileResult r;
        r.diagnostics.push_back({Diagnostic::Severity::FAILURE, {}, {},
                                 "a function file can't run by itself: import it into a script"});
        return r;
    }
    Expander expander(checked.graph);
    CompileResult tooBig;
    if (expander.Nodes(options.maxNodes + 1) > options.maxNodes)
    {
        tooBig.diagnostics.push_back({Diagnostic::Severity::FAILURE,
                                      {},
                                      {},
                                      "more than " + std::to_string(options.maxNodes) +
                                          " nodes with its function calls copied in"});
        return tooBig;
    }
    if (expander.Links(options.maxLinks + 1) > options.maxLinks)
    {
        tooBig.diagnostics.push_back({Diagnostic::Severity::FAILURE,
                                      {},
                                      {},
                                      "more than " + std::to_string(options.maxLinks) +
                                          " links with its function calls copied in"});
        return tooBig;
    }
    const Flat flat = expander.Run();
    return Compiler(flat, options).Run();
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
