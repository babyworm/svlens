#include "clock_rules.h"
#include "PackedOperands.h"
#include "bit_model.h"
#include "instance_members.h"
#include "sgdc_signal.h"
#include "slice_writers.h"
#include "sv-cdccheck/ast_utils.h"

#include "slang/ast/ASTVisitor.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/expressions/CallExpression.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/AllTypes.h"
#include "slang/ast/types/NetType.h"

#include <algorithm>
#include <charconv>
#include <map>
#include <set>

namespace sv_cdccheck {
namespace {
using namespace slang::ast;
using namespace clock_detail;
using Path = std::vector<std::string>;

constexpr auto activeGenerate = [](auto& self, const GenerateBlockSymbol& block) {
    if (!block.isUninstantiated)
        self.visitDefault(block);
};

struct Driver {
    std::string alias;
    const Expression* value = nullptr;
    const Expression* latch = nullptr;
    const Expression* select = nullptr;
    const Expression* alternate = nullptr;
    const PrimitiveInstanceSymbol* parity = nullptr;
    bool inverted = false;
};

// Ac_cdc05 also covers early fan-out from a synchronizer. A folded
// gate can clear a clock diagnosis without clearing that data path.
bool isClockRecord(const CrossingReport& r) {
    return r.rule == "Ac_cdc05" && r.relationship == "not_applicable";
}

// Proves from the logic of a clock, however it is written, that it cannot glitch: it is one signal, or an AND of
// such a clock and an enable that only changes while that clock is 0. In the model, constants are folded, and an OR
// is an AND of the inverted signals.
class GateProof {
public:
    struct Result {
        Bit source = BitGraph::False;    // the signal that the clock follows
        std::vector<Bit> enables;        // the flops and latches that open its gates
        std::unordered_set<Bit> latches; // the leaves that stand for what these latches hold
    };

    explicit GateProof(Compilation& compilation) : model(compilation) {}

    // Null if the clock of the block can glitch.
    const Result* prove(const ProceduralBlockSymbol& block) {
        const auto& clock = model.clocking(block);
        if (clock.problem)
            return nullptr;
        const auto [it, added] = results.try_emplace(clock.edge);
        if (added) {
            steps = 0;
            result = {};
            if (isClean(clock.edge) && steps <= MaxSteps)
                it->second = std::move(result);
        }
        if (!it->second)
            return nullptr;
        // The model has already moved the edge in front of some gates. Other blocks have the same edge behind others.
        result = *it->second;
        for (const auto& latch : clock.latches)
            result.enables.push_back(latch.second);
        return &result;
    }

    // The names of these flops, and of the registers and inputs that the latches read.
    std::set<std::string> enablesOf(const Result& of) const {
        std::set<std::string> names;
        auto seen = of.latches;
        seen.insert(of.source & ~Bit(1));
        for (auto stack = of.enables; !stack.empty();) {
            const Bit x = stack.back() & ~Bit(1);
            stack.pop_back();
            if (!seen.insert(x).second)
                continue;
            if (const auto n = model.graph.node(x); !BitGraph::isLeaf(n))
                stack.insert(stack.end(), {n.a, n.b, n.c});
            else if (auto name = nameOf(x); !name.empty())
                names.insert(std::move(name));
        }
        return names;
    }

    std::string nameOf(Bit leaf) const {
        const auto& l = model.graph.leafOf(leaf);
        return l.symbol ? l.symbol->getHierarchicalPath() + BitModel::selectOf(*l.symbol, l.bit) : std::string{};
    }

private:
    using Kind = BitGraph::Kind;
    using Known = std::unordered_map<Bit, Bit>; // the values of nodes while a clock is 1

    static constexpr int MaxSteps = 1 << 13; // for one clock, which also limits the recursion

    BitModel model;
    std::unordered_map<Bit, std::optional<Result>> results;
    Result result;
    int steps = 0;

    bool isClean(Bit clock) {
        const auto n = model.graph.node(clock);
        if (n.kind == Kind::And)
            return ++steps <= MaxSteps && (isGate(n.a, n.b) || isGate(n.b, n.a));
        result.source = clock;
        if (n.kind != Kind::Opaque)
            return n.kind == Kind::Input || n.kind == Kind::Register;
        const std::string_view what = model.graph.leafOf(clock).what;
        return what == BitModel::Undriven || what == BitModel::BlackBox;
    }

    bool isGate(Bit clock, Bit enable) {
        const auto before = result.enables.size();
        if (isClean(clock)) {
            Known high;
            assume(clock, high);
            if (isSteady(enable, high))
                return true;
        }
        result.enables.resize(before);
        return false;
    }

    // Notes what follows from `x` being 1. Both inputs of an AND are 1 then.
    void assume(Bit x, Known& known) {
        const auto n = model.graph.node(x);
        if (known.emplace(x & ~Bit(1), ~x & 1).second && n.kind == Kind::And && !(x & 1)) {
            assume(n.a, known);
            assume(n.b, known);
        }
    }

    // The value of `x` while the clock is 1.
    Bit under(Bit x, Known& known) {
        auto& g = model.graph;
        const Bit node = x & ~Bit(1);
        auto it = known.find(node);
        if (it == known.end()) {
            Bit value = node;
            const auto n = ++steps > MaxSteps ? BitGraph::Node{Kind::Pending} : g.node(node);
            if (n.kind == Kind::And)
                value = g.both(under(n.a, known), under(n.b, known));
            else if (n.kind == Kind::Xor)
                value = g.differ(under(n.a, known), under(n.b, known));
            else if (n.kind == Kind::Mux) {
                const Bit select = under(n.a, known);
                value = BitGraph::isConstant(select) ? under(select ? n.b : n.c, known)
                                                     : g.choose(select, under(n.b, known), under(n.c, known));
            }
            it = known.emplace(node, value).first;
        }
        return it->second ^ (x & 1);
    }

    // Whether `x` is made of latches that hold while the clock is 1, and of flops that only load when it falls.
    bool isSteady(Bit x, Known& high) {
        const auto& g = model.graph;
        x &= ~Bit(1);
        const auto n = g.node(x);
        if (++steps > MaxSteps)
            return false;
        if (n.kind == Kind::Register) {
            const auto& clock = model.clocking(x);
            result.enables.push_back(x);
            return !clock.problem && clock.controls.empty() && under(clock.edge, high) == BitGraph::False;
        }
        const Bit now = under(x, high), held = now & ~Bit(1);
        if (g.node(held).kind == Kind::Opaque && g.leafOf(held).symbol) {
            const auto word = model.value(*g.leafOf(held).symbol);
            const Bit latch = word.empty() ? held : word[g.leafOf(held).bit];
            if (latch != held && under(latch, high) == held && (x == held || x == (latch ^ (now & 1)))) {
                result.enables.push_back(latch);
                result.latches.insert(held);
                return true;
            }
        }
        return !BitGraph::isLeaf(n) && isSteady(n.a, high) && isSteady(n.b, high) &&
               (n.kind != Kind::Mux || isSteady(n.c, high));
    }
};

struct ClockRules {
    ClockRules(Compilation& comp, const ClockDatabase& db, const std::unordered_set<std::string>& safe, int stages,
               bool mux, std::vector<CrossingReport>& reports)
        : root(comp.getRoot()), db(db), safeMuxCells(safe), requiredStages(stages), checkClockMux(mux),
          reports(reports) {}

    const Symbol& root;
    const ClockDatabase& db;
    const std::unordered_set<std::string>& safeMuxCells;
    int requiredStages;
    bool checkClockMux;
    std::vector<CrossingReport>& reports;
    std::unordered_map<std::string, const Expression*> data;
    std::unordered_map<std::string, std::optional<bool>> levels;
    std::unordered_map<std::string, Driver> drivers;
    std::unordered_map<std::string, const Type*> packed;
    std::unordered_set<std::string> simplified, syncCells, complexOutputs;
    std::unordered_map<std::string, const FFNode*> flops;
    std::unordered_map<const FFNode*, std::vector<const FFEdge*>> inputs;
    std::set<std::pair<std::string, std::string>> emitted;
    std::unordered_set<std::string> visited, proven;
    std::optional<GateProof> proof;
    int models = 0;
    std::optional<BitModel> modeModel;
    BitModel::ScalarLevels modeLevels;

    BitModel& modeLogic() {
        if (!modeModel)
            modeModel.emplace(root.as<RootSymbol>().getCompilation(), modeLevels);
        return *modeModel;
    }

    PhaseControls phaseControls(Bit polarity) {
        auto& model = modeLogic();
        const auto& graph = model.graph;
        const auto support = graph.support(polarity);
        if (!support || support->empty() || support->size() > 32)
            return {};
        auto name = [&](Bit x) {
            const auto& leaf = graph.leafOf(x);
            return leaf.symbol->getHierarchicalPath() + BitModel::selectOf(*leaf.symbol, leaf.bit);
        };
        auto controls = std::make_shared<std::vector<PhaseControl>>();
        for (const auto bit : *support) {
            const bool reg = graph.node(bit).kind == BitGraph::Kind::Register;
            auto& control = controls->emplace_back(name(bit), reg, std::string{});
            if (reg) {
                const auto& clock = model.clocking(bit);
                if (!clock.problem && graph.node(clock.edge).kind == BitGraph::Kind::Input)
                    control.clock_root = name(clock.edge);
            }
        }
        std::ranges::sort(*controls, {}, &PhaseControl::signal);
        return controls;
    }

    void add(const std::string& name, Driver d) {
        if (name.empty())
            return;
        if (!drivers.emplace(name, std::move(d)).second)
            drivers[name] = {}; // never prove a gate through conflicting drivers
    }

    static const Expression* oneBit(const Expression& expr) {
        const auto& value = expr.unwrapImplicitConversions();
        if (!value.type || !expr.type || value.type->getBitWidth() != 1 || expr.type->getBitWidth() != 1 ||
            value.type->isFourState() != expr.type->isFourState())
            return nullptr;
        if (const auto* call = value.as_if<CallExpression>();
            call && call->isSystemCall() && call->arguments().size() == 1 &&
            (call->getSubroutineName() == "$signed" || call->getSubroutineName() == "$unsigned"))
            return oneBit(*call->arguments().front());
        // These wrappers preserve the sole bit. A wider operand is a
        // real reduction and must stay visible to the clock checker.
        if (const auto* concat = value.as_if<ConcatenationExpression>(); concat && concat->operands().size() == 1)
            return oneBit(*concat->operands().front());
        if (const auto* repeat = value.as_if<ReplicationExpression>())
            return oneBit(repeat->concat());
        if (const auto* unary = value.as_if<UnaryExpression>();
            unary && (unary->op == UnaryOperator::Plus || unary->op == UnaryOperator::BitwiseAnd ||
                      unary->op == UnaryOperator::BitwiseOr || unary->op == UnaryOperator::BitwiseXor))
            return oneBit(unary->operand());
        return &value;
    }

    void write(const std::string& name, const Expression& e, const Expression* latch = nullptr) {
        if (name.empty() || !e.type || !e.type->isIntegral())
            return;
        if (e.type->getBitWidth() != 1) {
            if (checkClockMux && !latch)
                add(name, {"", &e});
            return;
        }
        const auto* value = oneBit(e);
        if (!value)
            return add(name, {"", &e, latch});
        while (const auto* mux = value->as_if<ConditionalExpression>()) {
            if (!mux->knownSide())
                break;
            value = oneBit(*mux->knownSide());
            if (!value)
                return add(name, {"", &e, latch});
            if (!latch)
                simplified.insert(name);
        }
        if (const auto* mux = value->as_if<ConditionalExpression>();
            mux && mux->conditions.size() == 1 && !mux->conditions.front().pattern)
            add(name, {"", &mux->left(), latch, mux->conditions.front().expr, &mux->right()});
        else
            add(name, {latch ? "" : clockPath(*value), value, latch});
    }

    // The glitch rule trusts these outputs. Clock identity still depends
    // on the selected input, which only the elaborated RTL can establish.
    std::unordered_set<std::string> trustedOutputs;

    void collect(Compilation& compilation, ClockAliases* aliases = nullptr) {
        std::unordered_map<std::string, std::vector<std::pair<int64_t, int64_t>>> slices;
        auto visitor = makeVisitor(
            activeGenerate,
            [&](auto& self, const InstanceSymbol& inst) {
                const bool trusted =
                    !inst.isTopLevel() && safeMuxCells.contains(std::string(inst.getDefinition().name));
                if (trusted && !aliases)
                    return;
                for (const auto* conn : inst.getPortConnections()) {
                    if (!conn || !conn->getExpression())
                        continue;
                    const auto* port = conn->port.as_if<PortSymbol>();
                    if (!port || !port->getType().isIntegral() ||
                        (!checkClockMux && port->getType().getBitWidth() != 1))
                        continue;
                    const auto* part = port->getInternalExpr(); // of a port such as .ck(clocks[1])
                    if (!part && !port->internalSymbol)
                        continue;
                    const auto inside = part ? clockPath(*part) : port->internalSymbol->getHierarchicalPath();
                    if (inside.empty())
                        continue;
                    if (port->direction == ArgumentDirection::In)
                        write(inside, *conn->getExpression());
                    if (port->direction == ArgumentDirection::Out) {
                        const auto outside = clockPath(*conn->getExpression());
                        add(outside, {inside});
                        if (trusted && !outside.empty())
                            trustedOutputs.insert(outside);
                    }
                }
                self.visitDefault(inst);
            },
            [&](auto&, const PrimitiveInstanceSymbol& gate) {
                const auto pins = gate.getPortConnections();
                for (const auto* pin : primitiveOutputs(gate)) {
                    if (!pin)
                        continue;
                    const auto name = clockPath(*pin);
                    if (isParityGate(gate))
                        add(name, {.parity = &gate});
                    else if (gate.primitiveType.primitiveKind == PrimitiveSymbol::NOutput &&
                             gate.primitiveType.name == "buf" && pins.back())
                        write(name, *pins.back());
                    else
                        add(name, {});
                }
            },
            [&](auto&, const NetAliasSymbol& alias) {
                for (const auto* pin : alias.getNetReferences())
                    add(clockPath(*pin), {});
            },
            [&](auto&, const ContinuousAssignSymbol& assign) {
                const auto* a = assign.getAssignment().as_if<AssignmentExpression>();
                if (!a)
                    return;
                const auto name = clockPath(a->left());
                if (!name.empty()) {
                    write(name, a->right());
                    return;
                }
                splitAssignmentTargets(*a, [&](const auto&, const auto&, const Expression& target, const auto* rhs) {
                    if (auto part = clockPath(target); !part.empty()) {
                        if (rhs)
                            write(part, *rhs);
                        else
                            add(part, {});
                    } else if (const auto* signal = targetSignal(target)) {
                        if (auto bits = writtenBits(target))
                            slices[signal->getHierarchicalPath()].push_back(*bits);
                    }
                });
            },
            [&](auto&, const VariableSymbol& var) {
                if (checkClockMux && var.getType().isIntegral() && !var.getType().isScalar())
                    packed.emplace(var.getHierarchicalPath(), &var.getType());
            },
            [&](auto&, const NetSymbol& net) {
                if (checkClockMux && net.getType().isIntegral() && !net.getType().isScalar())
                    packed.emplace(net.getHierarchicalPath(), &net.getType());
                if (net.netType.netKind == NetType::Supply0 || net.netType.netKind == NetType::Supply1)
                    add(net.getHierarchicalPath(), {});
                if (const auto* e = net.getInitializer())
                    write(net.getHierarchicalPath(), *e);
            },
            [&](auto&, const ProceduralBlockSymbol& block) {
                const auto* body = &block.getBody();
                const auto* control = body->as_if<TimedStatement>();
                const bool combinational =
                    block.procedureKind == ProceduralBlockKind::AlwaysComb ||
                    (block.procedureKind == ProceduralBlockKind::Always && control && levelSensitive(control->timing));
                if (const auto latch = latchOf(block); latch.open) {
                    const auto path = latch.target ? clockPath(*latch.target) : std::string();
                    if (db.written_twice.contains(path))
                        add(path, {});
                    else if (latch.target)
                        write(path, *latch.value, latch.open);
                    return;
                }
                if (block.procedureKind == ProceduralBlockKind::AlwaysFF ||
                    (block.procedureKind == ProceduralBlockKind::Always && !combinational)) {
                    const auto* timed = body->as_if<TimedStatement>();
                    if (!timed)
                        return;
                    auto events = makeVisitor([&](auto&, const SignalEventControl& event) {
                        bool inverted = false;
                        const Scope* home = block.getParentScope();
                        const auto& clock = eventSignal(clockEvent(event, &home).expr, inverted, &home);
                        const auto name = eventLogic(clock, *home);
                        if (!drivers.contains(name))
                            write(name, clock);
                    });
                    timed->timing.visit(events);
                    if (const auto* a = soleUnconditionalAssignment(timed->stmt);
                        a && !a->timingControl && !a->isCompound() && a->left().type->getBitWidth() == 1)
                        data.emplace(clockPath(a->left()), &a->right());
                    return;
                } else if (combinational) {
                    if (control)
                        body = &control->stmt;
                    while (const auto* b = body->as_if<BlockStatement>())
                        body = &b->body;
                    if (const auto* test = body->as_if<ConditionalStatement>();
                        test && test->ifFalse && test->conditions.size() == 1 && !test->conditions.front().pattern) {
                        const auto* a = soleUnconditionalAssignment(test->ifTrue);
                        const auto* b = soleUnconditionalAssignment(*test->ifFalse);
                        if (a && b && !a->isCompound() && !b->isCompound() && a->left().type->getBitWidth() == 1 &&
                            clockPath(a->left()) == clockPath(b->left())) {
                            add(clockPath(a->left()),
                                {"", &a->right(), nullptr, test->conditions.front().expr, &b->right()});
                            return;
                        }
                    }
                } else
                    return;
                if (const auto* a = soleUnconditionalAssignment(*body); a && !a->timingControl && !a->isCompound())
                    write(clockPath(a->left()), a->right());
                else if (combinational) {
                    // A multi-statement block can also compute an unguarded
                    // clock. Require the complete gate proof for these writes.
                    std::vector<AssignInfo> writes;
                    collectAssignments(*body, writes);
                    for (const auto& write : writes)
                        complexOutputs.insert(clockPath(*write.target));
                }
            });
        compilation.getRoot().visit(visitor);
        // A full-word or slice write can drive the very same bit as an
        // indexed assignment. Disjoint lane drivers remain independent.
        for (auto& [name, d] : drivers) {
            if (!name.ends_with(']'))
                continue;
            std::string base;
            const auto bit = lane(name, base);
            if (!bit)
                continue;
            const auto ranges = slices.find(base);
            if (driver(base) || (ranges != slices.end() && std::ranges::any_of(ranges->second, [&](auto range) {
                                     return range.first <= *bit && *bit < range.second;
                                 }))) {
                d = {};
                if (aliases)
                    aliases->ambiguous.insert(name);
            }
        }
    }

    // Validate against the original circuit before any mode can fold a
    // clock or payload path. A valid parent symbol does not validate a select.
    void bindSgdcMode(ClockDatabase& clocks, const SdcConstraints& sdc, std::vector<SdcDiagnostic>& diagnostics) {
        auto& compilation = root.as<RootSymbol>().getCompilation();
        const auto& cases = sdc.sgdc_case_analysis;
        try {
            BitModel model(compilation);
            // Reset changes level between start and operation. Its aliases
            // (including inversions) cannot be fixed throughout both phases.
            std::unordered_set<Bit> resets;
            for (const auto& reset : sdc.resets) {
                const auto target = sgdc_detail::resolveSignalBits(model, compilation, reset.path);
                for (const Bit x : target.bits)
                    if (!BitGraph::isConstant(x))
                        resets.insert(x >> 1);
            }
            Bit mode = BitGraph::True;
            for (const auto& c : cases) {
                const auto target = sgdc_detail::resolveSignalBits(model, compilation, c.path);
                if (target.bits.size() != 1) {
                    diagnostics.push_back(
                        {c.line, "set_case_analysis '" + c.path + "' must match one bit of an elaborated signal"});
                    continue;
                }
                const Bit bit = target.bits.front();
                if (resets.contains(bit >> 1)) {
                    diagnostics.push_back({c.line, "set_case_analysis conflicts with reset " + c.path});
                    continue;
                }
                mode = model.graph.both(mode, c.high ? bit : BitGraph::invert(bit));
                if (mode == BitGraph::False) {
                    diagnostics.push_back(
                        {c.line, "set_case_analysis conflicts with the driver or another level at " + c.path});
                    break;
                }
            }
            if (mode != BitGraph::False && model.graph.alwaysTrue(BitGraph::invert(mode)))
                diagnostics.push_back(
                    {cases.front().line, "set_case_analysis levels conflict with one another or their RTL drivers"});
        } catch (const BitGraph::TooLarge&) {
            diagnostics.push_back({cases.front().line, "set_case_analysis is too large to validate"});
        }
        if (!diagnostics.empty()) {
            for (auto& d : diagnostics)
                d.message += ". SGDC mode assumptions ignored.";
            return;
        }
        for (const auto& c : cases) {
            clocks.sgdc_case_analysis.emplace(c.path, c.high);
            clocks.clock_case_analysis.emplace(c.path, c.high);
        }
    }

    void bindMode(ClockDatabase& clocks, const SdcConstraints& sdc, std::vector<SdcDiagnostic>& diagnostics) {
        // A pin fixes just that input. In particular it must not fix sibling
        // loads driven by the same wire, or match a port by its leaf alone.
        const auto& tops = root.as<RootSymbol>().topInstances;
        std::map<std::string, const SdcCaseAnalysis*> requested;
        std::unordered_map<std::string, const ValueSymbol*> matched;
        std::unordered_set<std::string> netNames;
        for (const auto& c : sdc.case_analysis) {
            auto name = c.target;
            std::replace(name.begin(), name.end(), '/', '.');
            if (tops.size() == 1) {
                const auto prefix = std::string(tops.front()->name) + ".";
                if (!name.starts_with(prefix))
                    name = prefix + name;
            }
            if (c.target_kind == "nets")
                netNames.insert(name.substr(name.rfind('.') + 1));
            auto [it, added] = requested.emplace(name, &c);
            if (!added && (it->second->high != c.high || it->second->target_kind != c.target_kind))
                diagnostics.push_back({c.line, "set_case_analysis conflict on " + name});
        }
        // An RTL net can be declared as logic and driven by an assign.
        // Do not bind an input or output port via its internal symbol.
        auto matchNet = [&](const ValueSymbol& value) {
            if (netNames.empty() || !netNames.contains(std::string(value.name)) || value.getFirstPortBackref() ||
                !value.getType().isIntegral() || value.getType().getBitWidth() != 1)
                return;
            const auto kind = value.getParentScope()->asSymbol().kind;
            if (kind != SymbolKind::InstanceBody && kind != SymbolKind::GenerateBlock)
                return;
            const auto name = value.getHierarchicalPath();
            const auto target = requested.find(name);
            const auto* d = driver(name);
            if (target != requested.end() && target->second->target_kind == "nets" &&
                !(d && d->alias.empty() && !d->value))
                matched.emplace(name, &value);
        };
        root.visit(makeVisitor(
            activeGenerate, [&](auto&, const NetSymbol& net) { matchNet(net); },
            [&](auto&, const VariableSymbol& var) { matchNet(var); },
            [&](auto& self, const InstanceSymbol& inst) {
                const auto path = inst.getHierarchicalPath() + ".";
                auto it = requested.lower_bound(path);
                if (it != requested.end() && it->first.starts_with(path)) {
                    for (const auto* member : inst.body.getPortList()) {
                        const auto* port = member->as_if<PortSymbol>();
                        if (!port || port->direction != ArgumentDirection::In || !port->internalSymbol ||
                            port->getInternalExpr() || !port->getType().isIntegral() ||
                            port->getType().getBitWidth() != 1)
                            continue;
                        const auto name = path + std::string(port->name);
                        const auto target = requested.find(name);
                        if (target != requested.end() &&
                            target->second->target_kind == (inst.isTopLevel() ? "ports" : "pins") &&
                            port->internalSymbol->getHierarchicalPath() == name) {
                            if (const auto* value = port->internalSymbol->as_if<ValueSymbol>())
                                matched.emplace(name, value);
                        }
                    }
                }
                self.visitDefault(inst);
            }));
        for (const auto& [name, c] : requested) {
            if (!matched.contains(name))
                diagnostics.push_back({c->line, "set_case_analysis get_" + c->target_kind + " '" + c->target +
                                                    "' must match one scalar input or internal signal of that kind"});
            else
                clocks.clock_case_analysis.emplace(name, c->high);
        }
        // Check the actual driving expression, including any constraint on
        // an upstream input, before simplifying a single mux.
        for (const auto& [name, c] : requested) {
            const auto* d = driver(name);
            if (!d || !d->value || d->latch)
                continue;
            auto actual = d->value;
            if (d->select) {
                const auto choose = level(*d->select);
                if (!choose)
                    continue;
                actual = *choose ? d->value : d->alternate;
            }
            if (level(*actual) == !c->high)
                diagnostics.push_back({c->line, "set_case_analysis conflicts with the driver of " + name});
        }
        // Pin assumptions are local, but their drivers can share a bit
        // through a slice or logic. Reject the mode only on a contradiction.
        if (diagnostics.empty() &&
            std::ranges::any_of(sdc.case_analysis, [](const auto& c) { return c.target_kind != "ports"; })) {
            try {
                auto& model = modeLogic();
                Bit mode = BitGraph::True;
                for (const auto& [name, c] : requested) {
                    const auto word = model.value(*matched.at(name));
                    if (word.size() == 1)
                        mode = model.graph.both(mode, c->high ? word[0] : BitGraph::invert(word[0]));
                }
                if (model.graph.alwaysTrue(BitGraph::invert(mode)))
                    diagnostics.push_back({sdc.case_analysis.front().line,
                                           "set_case_analysis levels conflict with one another or their RTL drivers"});
            } catch (const BitGraph::TooLarge&) {
                // The exact scalar checks above still apply.
                modeModel.reset();
            }
        }
        if (!diagnostics.empty()) {
            clocks.clock_case_analysis.clear();
            for (auto& d : diagnostics)
                d.message += ". Clock mode assumptions ignored.";
        } else if (!requested.empty()) {
            // Contradictions above must be checked against the original RTL.
            // Evaluate live phase controls under the accepted mode only.
            modeModel.reset();
            for (const auto& [name, c] : requested)
                modeLevels.emplace(matched.at(name), c->high);
        }
        levels.clear();
    }

    struct Parity {
        const Expression* first = nullptr;
        const Expression* second = nullptr;
        bool inverted = false;
    };

    // A single live pin can be a static alias. Two can describe a phase
    // choice, but only if the clock operand is independently identified.
    std::optional<Parity> parityInputs(const PrimitiveInstanceSymbol& gate) {
        Parity inputs;
        inputs.inverted = gate.primitiveType.name == "xnor";
        for (const auto* pin : gate.getPortConnections().subspan(1)) {
            if (!pin)
                return std::nullopt;
            // Slang can widen a two-state literal to a four-state pin.
            if (auto bit = level(*pin))
                inputs.inverted ^= *bit;
            else if (!oneBit(*pin))
                return std::nullopt;
            else if (!inputs.first)
                inputs.first = pin;
            else if (!inputs.second)
                inputs.second = pin;
            else
                return std::nullopt;
        }
        return inputs;
    }

    void fold() {
        // A constant mode can reach a mux or gate through parent pins.
        // Resolve those only after the complete alias graph is available.
        for (auto& [name, d] : drivers) {
            if (d.parity) {
                if (const auto inputs = parityInputs(*d.parity); inputs && !inputs->second) {
                    d.parity = nullptr;
                    d.value = inputs->first;
                    d.inverted = inputs->inverted;
                    if (d.value && !d.inverted)
                        d.alias = clockPath(*d.value);
                    simplified.insert(name);
                }
                continue;
            }
            if (d.value && d.value->type->getBitWidth() != 1)
                continue;
            if (d.select) {
                if (auto sel = level(*d.select)) {
                    if (!*sel)
                        d.value = d.alternate;
                    d.select = d.alternate = nullptr;
                    if (!d.latch && oneBit(*d.value)) {
                        d.alias = clockPath(*d.value);
                        if (!d.alias.empty())
                            simplified.insert(name);
                    }
                }
            }
            if (d.latch || d.select || !d.value)
                continue;
            const auto* op = d.value->as_if<BinaryExpression>();
            if (!op || (op->op != BinaryOperator::BinaryAnd && op->op != BinaryOperator::BinaryOr))
                continue;
            const bool pass = op->op == BinaryOperator::BinaryAnd;
            if (level(op->left()) == pass && oneBit(op->right()))
                d.alias = clockPath(op->right());
            else if (level(op->right()) == pass && oneBit(op->left()))
                d.alias = clockPath(op->left());
            if (!d.alias.empty())
                simplified.insert(name);
        }
    }

    const Driver* driver(const std::string& name) const {
        const auto it = drivers.find(name);
        return it == drivers.end() ? nullptr : &it->second;
    }

    // Reuse the same lane mapping for clock identity and for checking
    // upstream muxes. An unresolved driver, latch or live selector stops it.
    Driver clockDriver(const std::string& name) const {
        if (const auto* direct = driver(name))
            return *direct;
        std::string base;
        const auto bit = lane(name, base);
        const auto* parent = bit ? driver(base) : nullptr;
        if (!parent || parent->latch || parent->select)
            return {};
        if (const auto selected = selectedDriver(*parent, *bit))
            return *selected;
        return {};
    }

    std::string resolve(std::string name, bool* folded = nullptr,
                        std::unordered_map<std::string, std::string>* local = nullptr) const {
        std::unordered_set<std::string> seen;
        while (true) {
            // The structural clock scan handles instance outputs through
            // its cell policy. Only follow aliases up to that boundary.
            auto source = clockDriver(name).alias;
            if (local) {
                const auto* d = driver(name);
                if (source.empty() || (d && !d->value)) {
                    for (const auto& alias : seen)
                        local->emplace(alias, name);
                    local = nullptr;
                }
            }
            if (source.empty() || trustedOutputs.contains(name))
                return name;
            if (!seen.insert(name).second)
                return {};
            if (folded && simplified.contains(name))
                *folded = true;
            name = std::move(source);
        }
    }

    ClockDomain* domain(const std::string& clock) const {
        auto root = resolve(clock);
        if (auto branch = db.gate_branches.find(root); branch != db.gate_branches.end() && branch->second.gated)
            root = branch->second.origin;
        if (auto* d = db.domainForSignal(root))
            return d;
        for (const auto& d : db.domains)
            if (d->source && d->source->origin_signal == root)
                return d.get();
        return nullptr;
    }

    Path dependencies(const Driver& d) {
        Path result;
        for (auto* e : {d.value, d.alternate, d.select}) {
            if (!e || level(*e))
                continue;
            for (auto& dep : expressionDependencies(*e))
                result.push_back(std::move(dep));
        }
        return result;
    }

    using Receivers = std::vector<ClockDomain*>;
    using StageCounts = std::map<std::pair<std::string, Receivers>, int>;

    // Keep offsets relative to the LSB across ports with different declared
    // index ranges. Only expand a packed value when a gate reads a lane.
    std::optional<int> lane(const std::string& name, std::string& base) const {
        const auto pos = name.rfind(name.ends_with(']') ? '[' : '.');
        if (pos == std::string::npos)
            return {};
        base = name.substr(0, pos);
        auto type = packed.find(base);
        if (type == packed.end())
            return {};
        if (name[pos] == '.') {
            if (const auto* bundle = type->second->getCanonicalType().as_if<PackedStructType>()) {
                for (const auto& field : bundle->membersOfType<FieldSymbol>())
                    if (field.getType().getBitWidth() == 1 && field.name == name.substr(pos + 1))
                        return int(field.bitOffset);
            }
        } else if (type->second->hasFixedRange()) {
            const auto range = type->second->getFixedRange();
            const auto* end = name.data() + name.size() - 1;
            int index = 0;
            const auto [ptr, ec] = std::from_chars(name.data() + pos + 1, end, index);
            if (ec == std::errc{} && ptr == end && range.containsPoint(index) &&
                range.fullWidth() == type->second->getBitWidth())
                return range.translateIndex(index);
        }
        return {};
    }

    std::string bitPath(const std::string& base, int bit) const {
        auto type = packed.find(base);
        if (type == packed.end())
            return {};
        if (const auto* bundle = type->second->getCanonicalType().as_if<PackedStructType>()) {
            for (const auto& field : bundle->membersOfType<FieldSymbol>())
                if (field.getType().getBitWidth() == 1 && field.bitOffset == uint64_t(bit))
                    return base + "." + std::string(field.name);
        } else if (type->second->hasFixedRange()) {
            const auto range = type->second->getFixedRange();
            if (range.fullWidth() == type->second->getBitWidth() && unsigned(bit) < range.width())
                return base + "[" + std::to_string(range.right + (range.isLittleEndian() ? bit : -bit)) + "]";
        }
        return {};
    }

    // nullopt means the lane is tied off. An empty driver leaves the
    // provenance unresolved and must still produce a review hint.
    std::optional<Driver> bitDriver(const Expression& expr, int bit) const {
        const auto& value = expr.unwrapImplicitConversions();
        if (!value.type || !value.type->isIntegral() || !value.type->getBitWidth())
            return Driver{};
        if (unsigned(bit) >= value.type->getBitWidth()) {
            if (!value.type->isSigned())
                return std::nullopt;
            bit = int(value.type->getBitWidth()) - 1;
        }
        if (const auto* constant = value.getConstant(); constant && constant->isInteger() && !constant->hasUnknown())
            return std::nullopt;
        if (value.type->getBitWidth() == 1)
            return Driver{clockPath(value), &value};
        if (const auto* slice = value.as_if<RangeSelectExpression>()) {
            const auto& base = slice->value();
            if (auto indices = selectedIndices(value, base); indices && base.type->isIntegral()) {
                const auto range = base.type->getFixedRange();
                if (range.fullWidth() == base.type->getBitWidth())
                    return bitDriver(base, range.translateIndex(indices->right) + bit);
            }
            return Driver{};
        }
        const auto parts = svlens::inDeclarationOrder(value, positionalOperands(value));
        for (const auto* part : std::views::reverse(parts)) {
            if (!part || !part->type)
                return Driver{};
            const auto width = int(part->type->getBitWidth());
            if (bit < width)
                return bitDriver(*part, bit);
            bit -= width;
        }
        return Driver{bitPath(clockPath(value), bit)};
    }

    std::optional<Driver> selectedDriver(const Driver& parent, int bit) const {
        if (parent.value)
            return bitDriver(*parent.value, bit);
        return Driver{bitPath(parent.alias, bit)};
    }

    void enable(const std::string& name, Receivers receivers, Path& path, int stages, StageCounts& seen) {
        if (name.empty())
            return;
        // A bypass of the final stage can revisit a net at a smaller depth.
        auto [previous, fresh] = seen.emplace(std::pair{name, receivers}, stages);
        if (!fresh && previous->second <= stages)
            return;
        previous->second = stages;
        auto f = flops.find(name);
        const auto* d = driver(name);
        std::string base;
        std::optional<Driver> selected;
        const auto bit = lane(name, base);
        if (bit && f == flops.end() && !d) {
            f = flops.find(base);
            if (const auto* parent = driver(base)) {
                selected = selectedDriver(*parent, *bit);
                if (!selected)
                    return;
                if (selected->value || !selected->alias.empty())
                    d = &*selected;
            }
        }
        auto* source = f == flops.end() ? nullptr : f->second->domain;
        auto* clock = receivers.front();
        // Same-domain SGDC clocks can still have a pairwise async exception.
        // Check all receiving stages, including the gate's own clock.
        bool local = source && clock;
        bool related = false;
        if (local) {
            for (auto* receiver : receivers) {
                if (source->source == receiver->source || db.sameCaptureDomain(*source, *receiver))
                    continue;
                if (db.isAsynchronous(source, receiver)) {
                    clock = receiver;
                    local = false;
                    related = false;
                    break;
                }
                local = false;
                if (source->source && !source->source->sgdc_domain.empty() && receiver->source &&
                    source->source->sgdc_domain == receiver->source->sgdc_domain) {
                    clock = receiver;
                    related = true;
                }
            }
        }
        if (local) {
            const auto* ff = f->second;
            if (syncCells.contains(ff->hier_path))
                return;
            const int depth = stages + std::max(ff->shift_stages, 1);
            if (depth >= requiredStages)
                return;
            if (std::ranges::find(receivers, source) == receivers.end())
                receivers.push_back(source);
            path.push_back(name);
            for (const auto* edge : inputs[ff]) {
                if (!edge->source)
                    continue;
                // Walk backwards. Logic breaks a contiguous copy chain,
                // but an earlier pair may already have synchronized the input.
                const bool copy = !edge->control_only && !edge->has_comb_logic && !edge->indexed_write &&
                                  !std::ranges::any_of(edge->bit_routes, &BitRoute::control);
                const auto& upstream = edge->source->hier_path;
                if (!bit || ff->width == 1 || edge->bit_routes.empty()) {
                    enable(upstream, receivers, path, copy ? depth : 0, seen);
                    continue;
                }
                for (const auto& route : edge->bit_routes) {
                    int lane = *bit;
                    int count = depth;
                    if (ff->shift_step && !route.control && route.dst_hi == route.dst_lo + 1) {
                        // A tap sees only the stages between the serial
                        // input and its bit, in either shift direction.
                        const int moves = (lane - route.dst_lo) / ff->shift_step;
                        if (lane != route.dst_lo + moves * ff->shift_step)
                            continue; // another input reaches it
                        lane = route.dst_lo;
                        count = stages + 1 + moves;
                    }
                    if (lane < route.dst_lo || lane >= route.dst_hi || count >= requiredStages)
                        continue;
                    const auto origin = route.positional ? bitPath(upstream, route.src_lo + lane - route.dst_lo) : "";
                    enable(origin.empty() ? upstream : origin, receivers, path, copy ? count : 0, seen);
                }
            }
            path.pop_back();
            return;
        }
        if (f == flops.end() && d && !d->latch) {
            path.push_back(name);
            if (!d->alias.empty())
                enable(d->alias, receivers, path, stages, seen);
            else if (d->value)
                for (const auto& dep : dependencies(*d))
                    enable(dep, receivers, path, stages, seen);
            path.pop_back();
            return;
        }
        if (source && clock && !related && !db.isAsynchronous(source, clock))
            return;
        if (!emitted.emplace(path.front(), name).second)
            return;
        const bool caution = source && clock;
        CrossingReport r;
        r.rule = "Clock_enable";
        r.id = caution ? "CAUTION-0" : "INFO-0";
        r.category = caution ? ViolationCategory::Caution : ViolationCategory::Info;
        r.severity = caution ? Severity::Medium : Severity::Info;
        r.source_signal = name;
        r.dest_signal = path.front();
        r.source_domain = source;
        r.dest_domain = clock;
        r.path = {name};
        r.path.insert(r.path.end(), path.rbegin(), path.rend());
        r.relationship = related ? "same_source" : caution ? "asynchronous" : "unknown";
        if (related)
            r.rationale = "The gate enable and receiving clock share an SGDC domain but have different capture timing.";
        else
            r.rationale = caution
                              ? "The gate enable reaches the gate from another clock after " + std::to_string(stages) +
                                    " of " + std::to_string(requiredStages) + " required stages."
                              : "Gate enable or input clock domain is unresolved.";
        r.recommendation =
            "Check the enable and test mode constraints. Synchronize asynchronous controls before gating.";
        reports.push_back(std::move(r));
    }

    // A control that the flop does not wait for its clock with, whatever the name of its pin is.
    static bool hasAsyncControl(const FFNode& ff) {
        const auto* timed = ff.block ? ff.block->getBody().as_if<TimedStatement>() : nullptr;
        return timed ? timed->timing.kind != TimingControlKind::SignalEvent : ff.reset != nullptr;
    }

    // Only known two-state levels can disable paths. Unknowns, undriven wires
    // and cycles are not constants. Stop at sequential cells.
    std::optional<bool> level(const Expression& expr, unsigned depth = 0) {
        if (depth > 64 || !expr.type || expr.type->getBitWidth() != 1)
            return {};
        if (auto* value = expr.getConstant(); value && *value && value->isInteger() && !value->hasUnknown())
            return value->isTrue();
        const auto* scalar = oneBit(expr);
        if (!scalar)
            return {};
        const auto& e = *scalar;
        if (const auto* op = e.as_if<BinaryExpression>()) {
            const bool isAnd = op->op == BinaryOperator::BinaryAnd || op->op == BinaryOperator::LogicalAnd;
            const bool isOr = op->op == BinaryOperator::BinaryOr || op->op == BinaryOperator::LogicalOr;
            const bool same = op->op == BinaryOperator::Equality || op->op == BinaryOperator::BinaryXnor;
            const bool different = op->op == BinaryOperator::Inequality || op->op == BinaryOperator::BinaryXor;
            if (!isAnd && !isOr && !same && !different)
                return {};
            const auto a = level(op->left(), depth + 1), b = level(op->right(), depth + 1);
            if (same || different) {
                if (a && b)
                    return (*a == *b) == same;
                return {};
            }
            if (a == isOr || b == isOr)
                return isOr;
            if (a && b)
                return isAnd;
            return {};
        }
        if (const auto* op = e.as_if<UnaryExpression>();
            op && (op->op == UnaryOperator::BitwiseNot || op->op == UnaryOperator::LogicalNot)) {
            if (auto bit = level(op->operand(), depth + 1))
                return !*bit;
            return {};
        }
        if (const auto* mux = e.as_if<ConditionalExpression>(); mux && mux->conditions.size() == 1) {
            if (auto sel = level(*mux->conditions.front().expr, depth + 1))
                return level(*sel ? mux->left() : mux->right(), depth + 1);
            return {};
        }
        if (const auto name = clockPath(e); !name.empty()) {
            if (auto it = db.clock_case_analysis.find(name); it != db.clock_case_analysis.end())
                return it->second;
            const auto* d = driver(name);
            if (!d || d->latch || !d->value)
                return {};
            auto [result, fresh] = levels.try_emplace(name);
            if (!fresh)
                return result->second;
            std::optional<bool> bit;
            if (!d->select)
                bit = level(*d->value, depth + 1);
            else if (auto sel = level(*d->select, depth + 1))
                bit = level(*(*sel ? d->value : d->alternate), depth + 1);
            levels[name] = bit;
            return bit;
        }
        if (!expressionDependencies(e).empty())
            return {};
        // The design root has no scope a user function call can run in.
        bool calls = false;
        e.visit(makeVisitor([&](auto&, const CallExpression& call) { calls |= !call.isSystemCall(); }));
        if (calls)
            return {};
        // EvalContext(root) would bind the root's missing parent scope (UB); the root is itself a scope.
        EvalContext context(ASTContext(root.as<RootSymbol>(), LookupLocation::max));
        if (const auto v = e.eval(context); v && v.isInteger() && !v.hasUnknown())
            return v.isTrue();
        return {};
    }

    void info(const FFNode& f, const std::string& rule, const std::string& source, std::string reason,
              bool caution = false) {
        CrossingReport r;
        r.id = caution ? "CAUTION-0" : "INFO-0";
        r.category = caution ? ViolationCategory::Caution : ViolationCategory::Info;
        r.severity = caution ? Severity::Medium : Severity::Info;
        r.rule = rule;
        r.source_signal = source;
        r.dest_signal = f.hier_path;
        r.dest_domain = f.domain;
        r.relationship = "not_applicable";
        r.rationale = std::move(reason);
        r.recommendation = caution ? "Check clock connectivity and mode constraints."
                                   : "Review the inferred clock topology and constraints.";
        reports.push_back(std::move(r));
    }

    // Live muxes and parity gates end the static alias proof. Only the
    // phase analysis requests their operands, without merging domains.
    std::string phaseSource(const Driver& d, bool& inverted, Driver* branch = nullptr, Parity* parity = nullptr) {
        if (!d.value || d.latch || d.select)
            return {};
        inverted ^= d.inverted;
        const auto* e = oneBit(*d.value);
        while (e) {
            if (const auto* mux = e->as_if<ConditionalExpression>();
                mux && mux->conditions.size() == 1 && !mux->conditions.front().pattern) {
                const auto select = level(*mux->conditions.front().expr);
                if (!select) {
                    if (branch)
                        *branch = {"", &mux->left(), nullptr, mux->conditions.front().expr, &mux->right()};
                    return {};
                }
                e = oneBit(*select ? mux->left() : mux->right());
                continue;
            }
            if (const auto* unary = e->as_if<UnaryExpression>();
                unary && (unary->op == UnaryOperator::BitwiseNot || unary->op == UnaryOperator::LogicalNot)) {
                inverted = !inverted;
                e = oneBit(unary->operand());
                continue;
            }
            if (const auto* bit = e->as_if<ElementSelectExpression>()) {
                const auto& base = bit->value();
                if (base.type->isIntegral() && base.type->hasFixedRange()) {
                    const auto range = base.type->getFixedRange();
                    if (const auto high = level(bit->selector())) {
                        // A one-bit signed index selects -1 when high.
                        const int index = bit->selector().type->isSigned() ? -int(*high) : int(*high);
                        if (range.containsPoint(index))
                            return bitPath(clockPath(base), range.translateIndex(index));
                    }
                }
            }
            const auto* op = e->as_if<BinaryExpression>();
            if (!op)
                return clockPath(*e);
            using enum BinaryOperator;
            const bool equal = op->op == Equality || op->op == Inequality;
            if (!equal && op->op != BinaryXor && op->op != BinaryXnor && op->op != BinaryAnd && op->op != BinaryOr)
                return {};
            const auto a = level(op->left()), b = level(op->right());
            if (a.has_value() == b.has_value()) {
                if (parity && !a && (op->op == BinaryXor || op->op == BinaryXnor) && oneBit(op->left()) &&
                    oneBit(op->right()))
                    *parity = {&op->left(), &op->right(), op->op == BinaryXnor};
                // Slang widens an unsized zero in comparisons such as 0 == clk.
                if (equal && !a && !b)
                    return clockPath(eventSignal(*e, inverted));
                return {};
            }
            const bool fixed = a ? *a : *b;
            if (op->op == BinaryAnd || op->op == BinaryOr) {
                if (fixed != (op->op == BinaryAnd))
                    return {};
            } else
                inverted ^= fixed != (op->op == BinaryXnor || op->op == Equality);
            e = oneBit(a ? op->right() : op->left());
        }
        return {};
    }

    struct Evidence {
        bool safe = false;
        std::string reason;
        Path path;
        std::string pair;
    };

    std::unordered_map<std::string, Evidence> clocks;
    std::map<std::string, std::set<std::string>> groups;

    // Walk each branch separately. A shared leaf is evidence of reconvergence
    // only if it can reach this operator along more than one branch.
    void leaves(const std::string& node, std::set<std::string>& found, std::unordered_set<std::string>& seen) {
        const auto name = resolve(node);
        if (name.empty() || !seen.insert(name).second)
            return;
        const auto* d = driver(name);
        if (!d || d->latch || !d->value) {
            found.insert(name);
            return;
        }
        for (const auto& dep : dependencies(*d))
            leaves(dep, found, seen);
    }

    Evidence upstream(const std::string& clk) {
        trace(clk);
        auto ev = clocks.at(clk);
        if (ev.reason.empty())
            ev.safe = true;
        else
            ev.reason = "Before the clock gate at " + clk + ": " + ev.reason;
        return ev;
    }

    Evidence inspect(const std::string& name) {
        Evidence ret;
        const auto initial = clockDriver(name);
        const auto* d = &initial;
        if (d->parity) {
            ret.reason = "XOR/XNOR primitive with unresolved clock inputs.";
            ret.path = {name};
            return ret;
        }
        if (complexOutputs.contains(name)) {
            ret.reason = "Procedural logic on the clock path.";
            ret.path = {name};
            return ret;
        }
        if (!d->value)
            return ret;
        if (d->latch) {
            ret.reason = "A latch directly drives the clock pin.";
            ret.path = {name};
            return ret;
        }
        bool negative = false;
        if (const auto source = phaseSource(*d, negative); !source.empty() && source != name)
            return upstream(resolve(source));
        // Inspect the live operator even under an inversion or a
        // statically selected outer arm. A low latch downstream only
        // protects its own enable.
        Driver inner;
        while (!d->select) {
            const auto* value = oneBit(*d->value);
            if (!value)
                break;
            if (const auto* unary = value->as_if<UnaryExpression>();
                unary && (unary->op == UnaryOperator::BitwiseNot || unary->op == UnaryOperator::LogicalNot)) {
                value = oneBit(unary->operand());
                if (!value)
                    break;
            } else if (const auto* mux = value->as_if<ConditionalExpression>();
                       mux && mux->conditions.size() == 1 && !mux->conditions.front().pattern) {
                const Expression* sel = mux->conditions.front().expr;
                const auto fixed = level(*sel);
                if (!fixed) {
                    inner = {"", &mux->left(), nullptr, sel, &mux->right()};
                    d = &inner;
                    break;
                }
                value = *fixed ? &mux->left() : &mux->right();
            } else if (value == d->value)
                break;
            if (auto path = clockPath(*value); !path.empty())
                return upstream(resolve(path));
            inner = {"", value};
            d = &inner;
        }
        const auto* op = d->select ? nullptr : d->value->as_if<BinaryExpression>();
        const bool isAnd = op && op->op == BinaryOperator::BinaryAnd;
        const bool isOr = op && op->op == BinaryOperator::BinaryOr;
        if (isAnd || isOr) {
            auto gate = [&](const Expression& clock, const Expression& held) {
                const auto clk = resolve(clockPath(clock)), net = resolve(clockPath(held));
                if (clk.empty() || net.empty())
                    return false;
                const auto* latch = driver(net);
                if (latch && latch->latch) {
                    const bool low = resolve(oneBitInversionSource(*latch->latch)) == clk;
                    const bool high = resolve(clockPath(*latch->latch)) == clk;
                    if (isAnd ? low : high) {
                        StageCounts seen;
                        Path path{name, net};
                        // Resolve the physical latch phase through aliases, but
                        // honor a domain explicitly attached to the gate pin.
                        auto* capture = db.domainForSignal(clockPath(clock));
                        if (!capture || !capture->source ||
                            capture->source->declaration == ClockSource::Declaration::Inferred)
                            capture = domain(clk);
                        for (const auto& dep : dependencies(*latch))
                            enable(dep, {capture}, path, 0, seen);
                        ret = upstream(clk);
                    } else {
                        ret.reason = "Gate enable latch is transparent " +
                                     std::string(low    ? "low"
                                                 : high ? "high"
                                                        : "under an unrelated condition") +
                                     "; the gate needs the " + (isAnd ? "low" : "high") + " phase.";
                        ret.path = {clk, net};
                    }
                    return true;
                }
                const auto ff = flops.find(net);
                if (ff != flops.end() && ff->second->domain && resolve(ff->second->clock_path) == clk) {
                    if (ff->second->domain->edge == (isAnd ? Edge::Negedge : Edge::Posedge) &&
                        !hasAsyncControl(*ff->second)) {
                        StageCounts seen;
                        Path path{name};
                        enable(net, {ff->second->domain}, path, 0, seen);
                        ret = upstream(clk);
                    } else {
                        ret.reason = "Gate enable FF may change during the active clock phase.";
                        ret.path = {clk, net};
                    }
                    return true;
                }
                return false;
            };
            if (gate(op->left(), op->right()) || gate(op->right(), op->left()))
                return ret;
            ret.reason = "Clock gate has an unlatched input.";
        } else if (d->select) {
            const auto& sel = *d->select;
            ret.reason = "Dynamic clock mux.";
            auto a = resolve(clockPath(*d->value)), b = resolve(clockPath(*d->alternate));
            if (!a.empty() && !b.empty()) {
                if (a > b)
                    std::swap(a, b);
                ret.pair = a + " " + b;
                groups[ret.pair].insert(name);
            }
            if (!domain(a) || !domain(b))
                ret.reason += " A mux input has no resolved clock.";
            for (const auto& control : expressionDependencies(sel)) {
                ret.reason += " Select " + control + ".";
                auto f = flops.find(resolve(control));
                if (f != flops.end() && resolve(f->second->clock_path) == name)
                    ret.reason += " Selector feedback from the mux output clock.";
            }
        } else if (const auto* bit = d->value->as_if<ElementSelectExpression>();
                   bit && !bit->selector().getConstant()) {
            ret.reason = "Dynamic bit selection on the clock path.";
        } else if (const auto* slice = d->value->as_if<RangeSelectExpression>();
                   slice && !selectedIndices(*slice, slice->value())) {
            ret.reason = "Dynamic part selection on the clock path.";
        } else if (d->value->as_if<CallExpression>() || d->value->kind == ExpressionKind::Conversion) {
            ret.reason = "Clock driven by a call or conversion.";
        } else if (op) {
            ret.reason = (op->op == BinaryOperator::BinaryXor || op->op == BinaryOperator::BinaryXnor)
                             ? "XOR/XNOR on the clock path."
                             : "Combinational clock driver.";
        } else
            return ret;
        std::set<std::string> roots;
        bool joined = false;
        for (const auto& branch : dependencies(*d)) {
            std::set<std::string> found;
            std::unordered_set<std::string> seen;
            leaves(branch, found, seen);
            for (const auto& root : found)
                if (!roots.insert(root).second)
                    joined = true;
        }
        if (joined)
            ret.reason += " Multiple paths from the same source reconverge.";
        if (std::count_if(roots.begin(), roots.end(), [&](const auto& s) { return flops.contains(s); }) >= 2)
            ret.reason += " Several FF outputs drive this clock cone.";
        ret.path.assign(roots.begin(), roots.end());
        return ret;
    }

    // Whether the logic shows that a clock which inspect() has doubts about cannot glitch.
    bool isProven(const FFNode& f, const std::string& name) {
        constexpr int MaxModels = 16;
        if (!f.block || models > MaxModels)
            return false;
        try {
            if (!proof) {
                ++models;
                proof.emplace(root.as<RootSymbol>().getCompilation());
            }
            const auto* result = proof->prove(*f.block);
            if (result && requiredStages && proven.insert(name).second) {
                StageCounts seen;
                Path path{name};
                for (const auto& signal : proof->enablesOf(*result))
                    enable(signal, {domain(proof->nameOf(result->source))}, path, 0, seen);
            }
            return result;
        } catch (const std::exception&) { // the model is too large, which proves nothing
            proof.reset();
            return false;
        }
    }

    void trace(const std::string& clock) {
        if (clocks.try_emplace(clock).second)
            clocks.at(clock) = inspect(clock);
    }

    void review(const std::vector<std::unique_ptr<FFNode>>& nodes) {
        std::unordered_map<std::string, size_t> existing;
        std::unordered_set<std::string> suppressed;
        for (size_t i = 0; i < reports.size(); i++) {
            if (isClockRecord(reports[i]))
                existing.emplace(reports[i].dest_signal, i);
            if (reports[i].sync_type == SyncType::SyncCell)
                syncCells.insert(reports[i].dest_signal);
        }
        std::unordered_map<std::string, int> edges;
        for (const auto& f : nodes) {
            if (!f->domain || f->clock_path.empty())
                continue;
            const auto name = resolve(f->clock_path);
            edges[name] |= f->domain->edge == Edge::Posedge ? 1 : 2;
            trace(name);
        }
        for (const auto& ff : nodes) {
            const auto& f = *ff;
            if (!f.domain || f.clock_path.empty())
                continue;
            bool folded = false;
            const auto name = resolve(f.clock_path, &folded);
            if (name.empty())
                continue;
            const auto* d = driver(name);
            auto prior = existing.find(f.hier_path);
            auto clear = [&] {
                if (prior != existing.end())
                    suppressed.insert(f.hier_path);
            };
            if (const auto it = data.find(f.declared_path.empty() ? f.hier_path : f.declared_path);
                it != data.end() && !f.reset) {
                if (const auto bit = level(*it->second))
                    info(f, "Clock_data_constant", f.clock_path,
                         "The D input is constant " + std::to_string(*bit) + ".");
            }
            if (d && !d->latch && !d->select && d->value) {
                if (auto bit = level(*d->value)) {
                    clear();
                    info(f, "Clock_constant", name, "The clock pin is constant " + std::to_string(*bit) + ".", true);
                    continue;
                }
            }
            if (visited.insert(name).second) {
                if (edges[name] == 3)
                    info(f, "Clock_edges", name, "Both edges of this clock are used.");
                std::unordered_set<ClockSource*> seen;
                int depth = 0;
                for (auto* c = f.domain->source; c && seen.insert(c).second; c = c->master)
                    if (c->divide_by > 1)
                        ++depth;
                if (depth >= 2)
                    info(f, "Clock_divider", name, "Cascaded clock dividers at depth " + std::to_string(depth) + ".");
                if (name.ends_with("]"))
                    info(f, "Clock_driver", name, "A selected bus bit drives the clock pin.");
                else if (!depth && flops.contains(name))
                    info(f, "Clock_driver", name, "An FF output drives the clock pin without a recognized divider.");
            }
            if (!checkClockMux)
                continue;
            const auto& ev = clocks.at(name);
            const bool doubtful = prior != existing.end() || !ev.reason.empty();
            if (ev.safe || (folded && ev.reason.empty()) || (doubtful && isProven(f, name))) {
                clear();
                continue;
            }
            if (ev.reason.empty())
                continue;
            if (prior == existing.end()) {
                if (f.domain->source && (f.domain->source->type == ClockSource::Type::Generated ||
                                         f.domain->source->type == ClockSource::Type::Primary))
                    continue;
                CrossingReport r;
                r.id = "VIOLATION-CLKMUX-0";
                r.rule = "Ac_cdc05";
                r.category = ViolationCategory::Violation;
                r.severity = Severity::High;
                r.relationship = "not_applicable";
                r.source_signal = f.clock_path;
                r.dest_signal = f.hier_path;
                r.dest_domain = f.domain;
                r.recommendation = "Review the clock driver. Use a glitch-free primitive for clock switching.";
                reports.push_back(std::move(r));
            }
            auto& r = prior == existing.end() ? reports.back() : reports[prior->second];
            r.rationale = ev.reason;
            if (!ev.pair.empty() && groups[ev.pair].size() > 1)
                r.rationale += " Multiple muxes use the same inputs.";
            r.path = ev.path;
        }
        std::erase_if(reports, [&](const auto& r) { return isClockRecord(r) && suppressed.contains(r.dest_signal); });
    }
};
} // namespace

clock_detail::ClockAliases clock_detail::clockAliases(
    Compilation& compilation, ClockDatabase& db, const std::unordered_set<std::string>& safeMuxCells,
    const std::unordered_set<std::string>& events, const std::unordered_set<std::string>& plainEvents,
    const std::unordered_map<std::string, std::string>& gates, const std::unordered_set<std::string>& clockPins,
    const std::unordered_set<std::string>& ambiguous, const SdcConstraints* sdc,
    std::vector<SdcDiagnostic>& diagnostics) {
    std::vector<CrossingReport> unused;
    ClockRules checks{compilation, db, safeMuxCells, 0, true, unused};
    ClockAliases aliases;
    checks.collect(compilation, &aliases);
    db.clock_case_analysis.clear();
    db.sgdc_case_analysis.clear();
    if (sdc && !sdc->case_analysis.empty())
        checks.bindMode(db, *sdc, diagnostics);
    if (sdc && !sdc->sgdc_case_analysis.empty())
        checks.bindSgdcMode(db, *sdc, diagnostics);
    checks.fold();
    for (const auto& name : checks.simplified) {
        const auto* driver = checks.driver(name);
        if (driver && !driver->alias.empty())
            aliases.direct.emplace(name, driver->alias);
    }
    std::unordered_set<std::string> clockPathPins;
    db.mux_events.clear();
    db.event_drivers.clear();
    auto trace = [&](const std::string& event) {
        // The FF classifier can discover a clock after this driver graph
        // has been discarded. Preserve only live selects on event paths.
        const auto driver = checks.resolve(event, nullptr, &db.event_drivers);
        if (const auto* d = checks.driver(driver); d && d->select && !d->latch)
            db.mux_events.insert(event);
        auto name = event;
        while (!name.empty() && clockPathPins.insert(name).second) {
            // Continue to the gate input without aliasing its output.
            if (auto gate = gates.find(name); gate != gates.end()) {
                name = gate->second;
                continue;
            }
            const auto d = checks.clockDriver(name);
            auto source = d.alias;
            if (!source.empty())
                aliases.direct.emplace(name, source);
            else {
                bool inverted = false;
                if ((source = checks.phaseSource(d, inverted)).empty())
                    break;
                (inverted ? aliases.inverted : aliases.direct).emplace(name, source);
            }
            name = std::move(source);
        }
    };
    for (const auto& name : events)
        trace(name);
    for (const auto& name : plainEvents)
        trace(name);

    // Follow both arms without adding either to the transparent aliases.
    // Keep the root, polarity and shared control evidence of each event.
    // The mode graph is discarded when clock collection finishes.
    using Phase = ClockDatabase::PhasePath;
    auto combine = [&](const std::string& name, const Expression& selector, const Phase& high,
                       const Phase& low) -> Phase {
        if (high.root != low.root || (high.polarity == low.polarity && !high.live()))
            return {};
        // The source of a direct or inverted clock alias is a clock too,
        // even when only the alias occurs in an event control.
        auto unsafe = [&](const std::string& pin) {
            return pin == name || pin == low.root || ambiguous.contains(pin) || aliases.ambiguous.contains(pin) ||
                   clockPins.contains(pin) || clockPathPins.contains(pin) || checks.complexOutputs.contains(pin);
        };
        auto controls = expressionDependencies(selector);
        if (controls.empty())
            return {};
        std::unordered_set<std::string> visited;
        while (!controls.empty()) {
            auto pin = std::move(controls.back());
            controls.pop_back();
            if (!visited.insert(pin).second)
                continue;
            if (visited.size() > 128 || unsafe(pin))
                return {};
            const auto control = checks.clockDriver(pin);
            if (!control.alias.empty())
                controls.push_back(control.alias);
            else if (control.value && !control.latch) {
                for (auto& input : checks.dependencies(control))
                    controls.push_back(std::move(input));
            } else if (checks.driver(pin))
                return {};
        }
        // A slice or a function can hide a second clock. Follow the selected
        // bit to inputs and registers, stopping at unknown or cyclic logic.
        auto& model = checks.modeLogic();
        auto bits = model.value(selector);
        if (bits.size() != 1)
            return {};
        auto& graph = model.graph;
        const Bit select = bits.front();
        std::unordered_set<Bit> seenBits;
        while (!bits.empty()) {
            const Bit bit = bits.back() & ~Bit(1);
            bits.pop_back();
            if (!bit || !seenBits.insert(bit).second)
                continue;
            if (seenBits.size() > 1024)
                return {};
            const auto& n = graph.node(bit);
            if (!BitGraph::isLeaf(n)) {
                bits.insert(bits.end(), {n.a, n.b, n.c});
                continue;
            }
            const auto& leaf = graph.leafOf(bit);
            if (!leaf.symbol || (n.kind != BitGraph::Kind::Input && n.kind != BitGraph::Kind::Register))
                return {};
            const auto path = leaf.symbol->getHierarchicalPath();
            if (unsafe(path) || unsafe(path + BitModel::selectOf(*leaf.symbol, leaf.bit)))
                return {};
        }
        // Two selections by the same bit cancel, even through aliases.
        Bit polarity = graph.choose(select, high.polarity, low.polarity);
        if (graph.alwaysTrue(polarity))
            polarity = BitGraph::True;
        else if (graph.alwaysTrue(BitGraph::invert(polarity)))
            polarity = BitGraph::False;
        return {low.root, polarity};
    };
    std::unordered_map<std::string, Phase> memo;
    auto phase = [&](auto&& self, const std::string& name, unsigned depth) -> Phase {
        if (name.empty() || depth >= 128 || ambiguous.contains(name) || aliases.ambiguous.contains(name))
            return {};
        if (clockPins.contains(name))
            return {name};
        auto [it, fresh] = memo.try_emplace(name);
        if (!fresh)
            return it->second;
        auto& result = it->second;
        // Only the low-latched gate proof identifies a clock operand.
        // Following that operand gives no guarantee about enable timing.
        if (auto gate = gates.find(name); gate != gates.end())
            return result = self(self, gate->second, depth + 1);
        const auto d = checks.clockDriver(name);
        if (!d.value && d.alias.empty() && !d.select && !d.parity)
            return result = {name};
        auto follow = [&](auto&& descend, const Driver& input, unsigned level) -> Phase {
            if (level >= 128 || input.latch)
                return {};
            Driver branch;
            ClockRules::Parity parity;
            bool inverted = false;
            if (input.parity) {
                const auto pins = checks.parityInputs(*input.parity);
                if (!pins || !pins->second)
                    return {};
                parity = *pins;
            } else if (input.select)
                branch = input;
            else {
                const auto path =
                    input.alias.empty() ? checks.phaseSource(input, inverted, &branch, &parity) : input.alias;
                if (!branch.select && !parity.second) {
                    auto leg = self(self, path, level + 1);
                    leg.polarity ^= inverted;
                    return leg;
                }
            }
            if (parity.second) {
                // XOR is symmetric. Require exactly one declared clock and
                // validate the other operand like any live mux selector.
                if (clockPins.empty())
                    return {};
                const auto a = descend(descend, Driver{"", parity.first}, level + 1);
                const auto b = descend(descend, Driver{"", parity.second}, level + 1);
                const bool first = clockPins.contains(a.root);
                if (first == clockPins.contains(b.root))
                    return {};
                const auto& low = first ? a : b;
                auto high = low;
                high.polarity = BitGraph::invert(low.polarity);
                const auto& selector = first ? *parity.second : *parity.first;
                auto path = combine(name, selector, high, low);
                path.polarity ^= inverted != parity.inverted;
                return path;
            }
            if (!branch.value || !branch.alternate)
                return {};
            const auto high = descend(descend, Driver{"", branch.value}, level + 1);
            if (high.root.empty())
                return {};
            const auto low = descend(descend, Driver{"", branch.alternate}, level + 1);
            auto path = combine(name, *branch.select, high, low);
            path.polarity ^= inverted;
            return path;
        };
        return result = follow(follow, d, depth);
    };
    db.phase_paths.clear();
    try {
        for (const auto* group : {&events, &plainEvents}) {
            for (const auto& event : *group) {
                auto path = phase(phase, event, 0);
                if (!path.root.empty())
                    db.phase_paths.emplace(event, std::move(path));
            }
        }
    } catch (const BitGraph::TooLarge&) {
        db.phase_paths.clear();
    }
    // A sum of products can select the same phase as an XOR. Compare
    // the functions once before sharing control evidence across events.
    std::map<Bit, Bit> representatives;
    for (const auto& [event, path] : db.phase_paths)
        if (path.live())
            representatives.emplace(path.polarity & ~Bit(1), 0);
    if (representatives.size() > 1) {
        Word roots;
        for (const auto& [bit, rep] : representatives)
            roots.push_back(bit);
        checks.modeLogic().graph.mergeEquivalent(roots);
        size_t i = 0;
        for (auto& [bit, rep] : representatives)
            rep = roots[i++];
    }
    std::unordered_map<Bit, PhaseControls> controls;
    for (auto& [event, path] : db.phase_paths) {
        if (!path.live())
            continue;
        if (representatives.size() > 1)
            path.polarity = representatives.at(path.polarity & ~Bit(1)) ^ (path.polarity & 1);
        auto [it, fresh] = controls.try_emplace(path.polarity >> 1);
        if (fresh) {
            try {
                it->second = checks.phaseControls(path.polarity);
            } catch (const BitGraph::TooLarge&) {
                break;
            }
        }
        path.controls = it->second;
    }
    return aliases;
}

void appendClockRules(Compilation& compilation, const ClockDatabase& db,
                      const std::vector<std::unique_ptr<FFNode>>& nodes, const std::vector<FFEdge>& edges,
                      int requiredStages, std::vector<CrossingReport>& reports,
                      const std::unordered_set<std::string>& safeMuxCells, bool checkClockMux) {
    ClockRules checks{compilation, db, safeMuxCells, requiredStages, checkClockMux, reports};
    checks.collect(compilation);
    checks.fold();
    for (const auto& f : nodes) {
        checks.flops[f->hier_path] = f.get();
        if (!f->declared_path.empty())
            checks.flops.emplace(f->declared_path, f.get());
    }
    for (const auto& e : edges)
        checks.inputs[e.dest].push_back(&e);
    checks.review(nodes);
}

void dropSafeClockRecords(Compilation& compilation, const ClockDatabase& db,
                          const std::vector<std::unique_ptr<FFNode>>& nodes, const std::vector<FFEdge>& edges,
                          std::vector<CrossingReport>& reports, const std::unordered_set<std::string>& safeMuxCells) {
    std::vector<CrossingReport> reviewed;
    std::ranges::copy_if(reports, std::back_inserter(reviewed), isClockRecord);
    if (reviewed.empty())
        return;
    appendClockRules(compilation, db, nodes, edges, 0, reviewed, safeMuxCells, true);
    // A constant clock cannot glitch either, but only the extended checks have a record of its own for it.
    std::unordered_set<std::string> unsafe;
    for (const auto& r : reviewed)
        if (isClockRecord(r) || r.rule == "Clock_constant")
            unsafe.insert(r.dest_signal);
    std::erase_if(reports, [&](const auto& r) { return isClockRecord(r) && !unsafe.contains(r.dest_signal); });
}
} // namespace sv_cdccheck
