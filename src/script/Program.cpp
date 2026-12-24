#include "script/Program.h"

#include <algorithm>
#include <set>
#include <unordered_map>

namespace tg::script {

int Program::findVariable(std::string_view n) const
{
    for (std::size_t i = 0; i < variables.size(); ++i)
        if (variables[i].name == n)
            return static_cast<int>(i);
    return -1;
}

namespace {

Core coreFor(const std::string& type)
{
    static const std::unordered_map<std::string, Core> table{
        {"math.add", Core::MathAdd},          {"math.subtract", Core::MathSubtract},
        {"math.multiply", Core::MathMultiply}, {"math.divide", Core::MathDivide},
        {"math.modulo", Core::MathModulo},     {"math.negate", Core::MathNegate},
        {"math.abs", Core::MathAbs},           {"math.min", Core::MathMin},
        {"math.max", Core::MathMax},           {"math.clamp", Core::MathClamp},
        {"math.scale", Core::MathScale},       {"math.distance", Core::MathDistance},
        {"math.random_float", Core::RandomFloat}, {"math.random_int", Core::RandomInt},
        {"math.to_float", Core::ToFloat},      {"math.round", Core::Round},
        {"vec.make", Core::VecMake},           {"vec.split", Core::VecSplit},
        {"compare.equal", Core::Equal},        {"compare.not_equal", Core::NotEqual},
        {"compare.less", Core::Less},          {"compare.less_equal", Core::LessEqual},
        {"compare.greater", Core::Greater},    {"compare.greater_equal", Core::GreaterEqual},
        {"logic.and", Core::And},              {"logic.or", Core::Or},
        {"logic.not", Core::Not},              {"logic.select", Core::Select},
        {"text.join", Core::TextJoin},         {"text.from", Core::TextFrom},
        {"list.length", Core::ListLength},     {"list.get", Core::ListGet},
        {"list.contains", Core::ListContains}, {"list.random", Core::ListRandom},
        {"var.get", Core::VarGet},             {"var.set", Core::VarSet},
        {"timer.start", Core::TimerStart},     {"timer.stop", Core::TimerStop},
        {"debug.log", Core::DebugLog},         {"tanks.none", Core::TanksNone},
    };
    const auto it = table.find(type);
    return it == table.end() ? Core::Host : it->second;
}

class Compiler {
public:
    Compiler(const Graph& g, const CompileOptions& options) : m_g(g), m_opt(options) {}

    CompileResult run()
    {
        m_p.name = m_g.name;
        m_p.variables = m_g.variables;
        for (const Variable& v : m_g.variables)
            m_p.initialVariables.push_back(Value::fromLiteral(v.type, v.initial));
        for (const Node& n : m_g.nodes)
            m_p.nodeIds.push_back(n.id);

        allocateOutputs();
        allocateInputs();
        if (!m_errors.empty())
            return finish();
        describeSlots();
        for (std::size_t i = 0; i < m_g.nodes.size(); ++i) {
            const Node& n = m_g.nodes[i];
            if (n.decl->kind == NodeKind::Event || n.decl->kind == NodeKind::Hook)
                emitEntry(i);
        }
        for (std::size_t i = 0; i < m_g.nodes.size(); ++i) {
            const Node& n = m_g.nodes[i];
            if ((n.decl->kind == NodeKind::Action || n.decl->kind == NodeKind::Flow) && !n.owners.empty())
                emitBlock(i);
        }
        for (const auto& [at, target] : m_fixups) {
            Instr& ins = m_p.code[at.first];
            const auto it = m_labels.find(target);
            const std::int32_t pc = it == m_labels.end() ? -1 : it->second;
            (at.second == 0 ? ins.a : ins.b) = pc;
        }
        return finish();
    }

private:
    const Graph& m_g;
    const CompileOptions& m_opt;
    Program m_p;
    std::vector<Diagnostic> m_errors;
    std::vector<std::vector<std::int32_t>> m_outReg; // [node][output pin]
    std::vector<std::vector<std::int32_t>> m_inReg;  // [node][input pin] (-1 for exec)
    std::vector<std::vector<std::pair<std::int32_t, std::int32_t>>> m_converts; // [node] (dest, source)
    std::vector<std::int32_t> m_callOf;  // [node] call index, or -1
    std::vector<std::int32_t> m_stateOf; // [node] gate / do-once state slot
    std::map<std::pair<std::size_t, std::size_t>, std::int32_t> m_labels;            // (node, exec input) -> pc
    std::vector<std::pair<std::pair<std::size_t, int>, std::pair<std::size_t, std::size_t>>> m_fixups;

    CompileResult finish()
    {
        CompileResult r;
        r.diagnostics = std::move(m_errors);
        if (r.diagnostics.empty())
            r.program = std::move(m_p);
        return r;
    }

    void error(std::size_t node, const std::string& pin, const std::string& message)
    {
        m_errors.push_back({Diagnostic::Severity::Error, m_g.nodes[node].id, pin, message});
    }

    std::int32_t newRegister(Value initial = {})
    {
        m_p.registers.push_back(std::move(initial));
        return static_cast<std::int32_t>(m_p.registers.size() - 1);
    }

    std::int32_t emit(Op op, std::int32_t a = 0, std::int32_t b = 0, std::int32_t node = -1)
    {
        m_p.code.push_back({op, a, b, node});
        return static_cast<std::int32_t>(m_p.code.size() - 1);
    }

    std::int32_t pc() const { return static_cast<std::int32_t>(m_p.code.size()); }

    void allocateOutputs()
    {
        m_outReg.resize(m_g.nodes.size());
        m_callOf.assign(m_g.nodes.size(), -1);
        m_stateOf.assign(m_g.nodes.size(), -1);
        for (std::size_t i = 0; i < m_g.nodes.size(); ++i) {
            const Node& n = m_g.nodes[i];
            for (std::size_t p = 0; p < n.decl->outputs.size(); ++p)
                m_outReg[i].push_back(n.decl->outputs[p].type.isExec() ? -1 : newRegister(Value::zero(n.outputType(p))));
        }
    }

    void describeSlots()
    {
        m_p.nodes.resize(m_g.nodes.size());
        for (std::size_t i = 0; i < m_g.nodes.size(); ++i) {
            const Node& n = m_g.nodes[i];
            NodeSlots& s = m_p.nodes[i];
            s.type = n.decl->type;
            s.pure = n.decl->kind == NodeKind::Pure;
            for (std::size_t p = 0; p < n.decl->inputs.size(); ++p)
                if (!n.decl->inputs[p].type.isExec())
                    s.inputs.push_back({n.decl->inputs[p].name, n.inputType(p), m_inReg[i][p]});
            for (std::size_t p = 0; p < n.decl->outputs.size(); ++p)
                if (!n.decl->outputs[p].type.isExec())
                    s.outputs.push_back({n.decl->outputs[p].name, n.outputType(p), m_outReg[i][p]});
        }
    }

    Value constantFor(std::size_t node, std::size_t pin)
    {
        const Node& n = m_g.nodes[node];
        const PinDecl& p = n.decl->inputs[pin];
        const ValueType type = n.inputType(pin);
        Json literal;
        if (n.literals.contains(p.name))
            literal = n.literals[p.name];
        else if (!p.defaultValue.is_null())
            literal = p.defaultValue;
        else
            return Value::zero(type);
        if (type.base == BaseType::Entity) {
            const auto id = Guid::parse(literal.get<std::string>());
            const auto index = id && m_opt.entityIndex ? m_opt.entityIndex(*id) : std::nullopt;
            if (!index) {
                error(node, p.name, m_opt.entityIndex ? "no entity " + literal.get<std::string>() + " in the map"
                                                      : "entity ids need a map to compile against");
                return Value::entity(-1);
            }
            return Value::entity(*index);
        }
        if (type.base == BaseType::Float && literal.is_number_integer())
            return Value::number(static_cast<float>(literal.get<double>()));
        return Value::fromLiteral(type, literal);
    }

    void allocateInputs()
    {
        m_inReg.resize(m_g.nodes.size());
        m_converts.resize(m_g.nodes.size());
        for (std::size_t i = 0; i < m_g.nodes.size(); ++i) {
            const Node& n = m_g.nodes[i];
            for (std::size_t p = 0; p < n.decl->inputs.size(); ++p) {
                if (n.decl->inputs[p].type.isExec()) {
                    m_inReg[i].push_back(-1);
                    continue;
                }
                const int link = m_g.linkInto(i, p);
                if (link < 0) {
                    m_inReg[i].push_back(newRegister(constantFor(i, p)));
                    continue;
                }
                const Link& l = m_g.links[static_cast<std::size_t>(link)];
                const std::int32_t source = m_outReg[l.from.node][l.from.pin];
                const ValueType from = m_g.nodes[l.from.node].outputType(l.from.pin);
                const ValueType to = n.inputType(p);
                if (from.base == BaseType::Int && to.base == BaseType::Float && !from.list) {
                    const std::int32_t temp = newRegister();
                    m_converts[i].push_back({temp, source});
                    m_inReg[i].push_back(temp);
                } else {
                    m_inReg[i].push_back(source); // the same type, or int <-> team (both ints)
                }
            }
            if (n.decl->type == "flow.gate" && m_g.linkInto(i, static_cast<std::size_t>(n.decl->inputIndex("start_open"))) >= 0)
                error(i, "start_open", "must be a value in \"inputs\", not a link");
            makeCall(i);
        }
    }

    void makeCall(std::size_t i)
    {
        const Node& n = m_g.nodes[i];
        const NodeKind kind = n.decl->kind;
        if (kind == NodeKind::Event || kind == NodeKind::Hook || kind == NodeKind::Flow ||
            n.decl->special == NodeSpecial::HookReturn || n.decl->special == NodeSpecial::CallPrevious)
            return;
        Call c;
        c.core = coreFor(n.type);
        c.decl = n.decl;
        c.t = n.wildcard.value_or(ValueType{});
        c.variable = n.variableIndex;
        c.perTank = n.variableIndex >= 0 &&
                    m_g.variables[static_cast<std::size_t>(n.variableIndex)].scope == VariableScope::Tank;
        c.node = static_cast<std::int32_t>(i);
        for (std::size_t p = 0; p < n.decl->inputs.size(); ++p) {
            if (n.decl->inputs[p].type.isExec())
                continue;
            if (c.in.size() < 32 && (m_g.linkInto(i, p) >= 0 || n.literals.contains(n.decl->inputs[p].name)))
                c.given |= 1u << c.in.size();
            c.in.push_back(m_inReg[i][p]);
        }
        for (std::size_t p = 0; p < n.decl->outputs.size(); ++p)
            if (!n.decl->outputs[p].type.isExec())
                c.out.push_back(m_outReg[i][p]);
        m_callOf[i] = static_cast<std::int32_t>(m_p.calls.size());
        m_p.calls.push_back(std::move(c));
    }

    // Works out the pure nodes an exec node's inputs need, deepest first.
    void emitPure(std::size_t node)
    {
        std::set<std::size_t> done;
        std::function<void(std::size_t)> need = [&](std::size_t n) {
            for (std::size_t p = 0; p < m_g.nodes[n].decl->inputs.size(); ++p) {
                const int link = m_g.linkInto(n, p);
                if (link < 0)
                    continue;
                const std::size_t src = m_g.links[static_cast<std::size_t>(link)].from.node;
                if (m_g.nodes[src].decl->kind != NodeKind::Pure || done.contains(src))
                    continue;
                done.insert(src);
                need(src);
                for (const auto& [dst, from] : m_converts[src])
                    emit(Op::Convert, dst, from, static_cast<std::int32_t>(src));
                emit(Op::Eval, m_callOf[src], 0, static_cast<std::int32_t>(src));
            }
        };
        need(node);
        for (const auto& [dst, from] : m_converts[node])
            emit(Op::Convert, dst, from, static_cast<std::int32_t>(node));
    }

    // Jump to what an exec output leads to (or return), patched later.
    void emitContinue(std::size_t node, std::string_view output)
    {
        const int pin = m_g.nodes[node].decl->outputIndex(output);
        const auto links = m_g.linksFrom(node, static_cast<std::size_t>(pin));
        if (links.empty()) {
            emit(Op::Return, 0, 0, static_cast<std::int32_t>(node));
            return;
        }
        const Link& l = m_g.links[links[0]];
        const std::int32_t at = emit(Op::Jump, 0, 0, static_cast<std::int32_t>(node));
        m_fixups.push_back({{static_cast<std::size_t>(at), 0}, {l.to.node, l.to.pin}});
    }

    bool connected(std::size_t node, std::string_view output) const
    {
        const int pin = m_g.nodes[node].decl->outputIndex(output);
        return !m_g.linksFrom(node, static_cast<std::size_t>(pin)).empty();
    }

    void label(std::size_t node, std::string_view input)
    {
        m_labels[{node, static_cast<std::size_t>(m_g.nodes[node].decl->inputIndex(input))}] = pc();
    }

    void emitEntry(std::size_t i)
    {
        const Node& n = m_g.nodes[i];
        if (!connected(i, "then"))
            return;
        Entry e;
        e.pc = pc();
        e.node = static_cast<std::int32_t>(i);
        for (std::size_t p = 1; p < n.decl->outputs.size(); ++p)
            e.args.push_back(m_outReg[i][p]);
        emitContinue(i, "then");
        if (n.decl->kind == NodeKind::Hook)
            m_p.hooks[n.type] = std::move(e);
        else
            m_p.events[n.type].push_back(std::move(e));
    }

    std::int32_t stateSlot(std::size_t i, bool initial)
    {
        if (m_stateOf[i] < 0) {
            m_stateOf[i] = static_cast<std::int32_t>(m_p.stateInitial.size());
            m_p.stateInitial.push_back(initial);
        }
        return m_stateOf[i];
    }

    void emitBlock(std::size_t i)
    {
        const Node& n = m_g.nodes[i];
        const auto node = static_cast<std::int32_t>(i);
        const std::string& type = n.type;
        if (type == "flow.branch") {
            label(i, "exec");
            emitPure(i);
            const std::int32_t test = emit(Op::JumpIfFalse, m_inReg[i][1], 0, node);
            emitContinue(i, "true");
            m_p.code[static_cast<std::size_t>(test)].b = pc();
            emitContinue(i, "false");
        } else if (type == "flow.sequence") {
            label(i, "exec");
            std::vector<std::string> outs;
            for (int k = 1; k <= 6; ++k)
                if (connected(i, "then" + std::to_string(k)))
                    outs.push_back("then" + std::to_string(k));
            if (outs.empty())
                emit(Op::Return, 0, 0, node);
            for (std::size_t k = 0; k < outs.size(); ++k) {
                if (k + 1 < outs.size())
                    emit(Op::PushReturn, pc() + 2, 0, node);
                emitContinue(i, outs[k]);
            }
        } else if (type == "flow.for_each") {
            label(i, "exec");
            emitPure(i);
            Loop loop;
            loop.list = newRegister();
            loop.counter = newRegister();
            loop.item = m_outReg[i][static_cast<std::size_t>(n.decl->outputIndex("item"))];
            loop.index = m_outReg[i][static_cast<std::size_t>(n.decl->outputIndex("index"))];
            loop.itemType = n.wildcard.value_or(ValueType{});
            const auto index = static_cast<std::int32_t>(m_p.loops.size());
            m_p.loops.push_back(loop);
            emit(Op::ForEachStart, index, m_inReg[i][1], node);
            const std::int32_t next = emit(Op::ForEachNext, index, 0, node);
            if (connected(i, "body")) {
                emit(Op::PushReturn, next, 0, node);
                emitContinue(i, "body");
            } else {
                emit(Op::Jump, next, 0, node);
            }
            m_p.code[static_cast<std::size_t>(next)].b = pc();
            emitContinue(i, "completed");
        } else if (type == "flow.delay") {
            label(i, "exec");
            emitPure(i);
            const std::int32_t at = emit(Op::Delay, m_inReg[i][1], 0, node);
            m_p.code[static_cast<std::size_t>(at)].b = pc();
            emitContinue(i, "then");
        } else if (type == "flow.gate") {
            const std::size_t startPin = static_cast<std::size_t>(n.decl->inputIndex("start_open"));
            const bool open = m_p.registers[static_cast<std::size_t>(m_inReg[i][startPin])].asBool();
            const std::int32_t slot = stateSlot(i, open);
            label(i, "enter");
            emit(Op::GateEnter, slot, 0, node);
            emitContinue(i, "exit");
            label(i, "open");
            emit(Op::GateSet, slot, 1, node);
            label(i, "close");
            emit(Op::GateSet, slot, 0, node);
            label(i, "toggle");
            emit(Op::GateSet, slot, 2, node);
        } else if (type == "flow.do_once") {
            const std::int32_t slot = stateSlot(i, false);
            label(i, "exec");
            emit(Op::OnceEnter, slot, 0, node);
            emitContinue(i, "then");
            label(i, "reset");
            emit(Op::OnceReset, slot, 0, node);
        } else if (n.decl->special == NodeSpecial::HookReturn) {
            label(i, "exec");
            emitPure(i);
            emit(Op::HookReturn, m_inReg[i][1], 0, node);
        } else if (n.decl->special == NodeSpecial::CallPrevious) {
            label(i, "exec");
            emit(Op::CallPrevious, m_outReg[i][1], 0, node);
            emitContinue(i, "then");
        } else {
            label(i, "exec");
            emitPure(i);
            emit(Op::Eval, m_callOf[i], 0, node);
            emitContinue(i, "then");
        }
    }
};

} // namespace

CompileResult compile(const CheckResult& checked, const CompileOptions& options)
{
    if (!checked.ok()) {
        CompileResult r;
        r.diagnostics = checked.diagnostics;
        return r;
    }
    return Compiler(checked.graph, options).run();
}

CompileResult compileFile(const std::filesystem::path& file, const CompileOptions& options, const CheckOptions& check)
{
    CompileResult r = compile(loadGraphFile(file, check), options);
    if (r.program)
        r.program->source = file;
    return r;
}

} // namespace tg::script
