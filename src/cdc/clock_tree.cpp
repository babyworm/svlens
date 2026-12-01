#include "sv-cdccheck/clock_tree.h"
#include "sv-cdccheck/ast_utils.h"
#include "ContinuousAssignment.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/TimingControl.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/SemanticFacts.h"
#include "slang/ast/Expression.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/LSPUtilities.h"
#include "slang/ast/ASTVisitor.h"
#include "slang/ast/Statement.h"
#include "slang/ast/types/AllTypes.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace sv_cdccheck {

ClockTreeAnalyzer::ClockTreeAnalyzer(slang::ast::Compilation& compilation,
                                     ClockDatabase& clock_db)
    : compilation_(compilation), clock_db_(clock_db) {}

void ClockTreeAnalyzer::loadSdc(const SdcConstraints& sdc) {
    sdc_ = sdc;
}

// ── Ac_cdc05: comb-driven clock detector ──

namespace {

bool isCombDriverExpr(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    const auto* current = &expr;
    while (current->kind == EK::Conversion)
        current = &current->as<slang::ast::ConversionExpression>().operand();
    return current->kind == EK::ConditionalOp ||
           current->kind == EK::BinaryOp ||
           current->kind == EK::UnaryOp;
}

// Resolve `cond ? a : b` whose condition is a compile-time constant
// (`localparam USE_INV = 0; wire g = USE_INV ? ~clk : clk;`) to the branch
// it always selects: a constant select is a buffer, not a clock mux.
const slang::ast::Expression& foldConstantSelects(const slang::ast::Expression& expr, const slang::ast::Symbol& scope) {
    using EK = slang::ast::ExpressionKind;
    const auto* current = &expr;
    while (current->kind == EK::Conversion)
        current = &current->as<slang::ast::ConversionExpression>().operand();
    if (current->kind != EK::ConditionalOp)
        return expr;
    const auto& cond = current->as<slang::ast::ConditionalExpression>();
    if (cond.conditions.size() != 1 || cond.conditions.front().pattern || !cond.conditions.front().expr)
        return expr;
    slang::ast::EvalContext context(scope);
    const auto value = cond.conditions.front().expr->eval(context);
    if (!value || !value.isInteger() || value.hasUnknown())
        return expr;
    return foldConstantSelects(value.isTrue() ? cond.left() : cond.right(), scope);
}

// Visit `scope` and every instantiated generate block nested in it. Generate
// blocks share their enclosing instance's clocking, so clock and driver scans
// must not stop at inst.body.
template <typename Fn> void forEachScope(const slang::ast::Scope& scope, const Fn& fn) {
    fn(scope);
    for (auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
            if (!gen.isUninstantiated)
                forEachScope(gen, fn);
        } else if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            for (auto* entry : member.as<slang::ast::GenerateBlockArraySymbol>().entries)
                if (entry && !entry->isUninstantiated)
                    forEachScope(*entry, fn);
        }
    }
}

// Collect combinational edges by elaborated symbol. A parent, generate block
// and sibling can reference the same interface member in any source order.
class TopInputReach {
public:
    void collect(const slang::ast::InstanceSymbol& inst) {
        using namespace slang::ast;
        forEachScope(inst.body, [&](const Scope& scope) {
            for (const auto& member : scope.members()) {
                if (const auto* assign = svlens::continuousAssignment(member)) {
                    addAssignment(*assign, scope);
                } else if (member.kind == SymbolKind::ProceduralBlock) {
                    const auto& block = member.as<ProceduralBlockSymbol>();
                    using PK = ProceduralBlockKind;
                    if (block.procedureKind != PK::AlwaysComb && block.procedureKind != PK::AlwaysLatch &&
                        block.procedureKind != PK::Always)
                        continue;
                    const auto& body = block.getBody();
                    if (block.procedureKind == PK::Always && body.kind == StatementKind::Timed &&
                        body.as<TimedStatement>().timing.kind != TimingControlKind::ImplicitEvent)
                        continue;
                    auto visitor =
                        makeVisitor([&](auto&, const AssignmentExpression& assign) { addAssignment(assign, scope); });
                    body.visit(visitor);
                } else if (member.kind == SymbolKind::Instance) {
                    const auto& child = member.as<InstanceSymbol>();
                    for (const auto* conn : child.getPortConnections()) {
                        if (!conn || conn->port.kind != SymbolKind::Port)
                            continue;
                        const auto& port = conn->port.as<PortSymbol>();
                        if (port.direction == ArgumentDirection::In && port.internalSymbol && conn->getExpression())
                            addReads(*conn->getExpression(), *port.internalSymbol);
                    }
                    collect(child);
                }
            }
        });
    }

    void propagate(const slang::ast::PortSymbol& port, ClockDatabase& db) const {
        std::vector<const slang::ast::Symbol*> pending{port.internalSymbol};
        std::unordered_set<const slang::ast::Symbol*> seen;
        while (!pending.empty()) {
            const auto* symbol = pending.back();
            pending.pop_back();
            if (!seen.insert(symbol).second)
                continue;
            db.top_input_reach[symbol->getHierarchicalPath()].emplace_back(port.name);
            if (auto it = edges_.find(symbol); it != edges_.end())
                pending.insert(pending.end(), it->second.begin(), it->second.end());
        }
    }

private:
    std::unordered_map<const slang::ast::Symbol*, std::vector<const slang::ast::Symbol*>> edges_;

    void addReads(const slang::ast::Expression& rhs, const slang::ast::Symbol& target) {
        visitSetupReads(rhs, [&](const auto& source) { edges_[&source].push_back(&target); });
    }

    void addAssignment(const slang::ast::AssignmentExpression& assign, const slang::ast::Scope& scope) {
        using namespace slang::ast;
        EvalContext context(scope.asSymbol());
        LSPUtilities::expandIndirectLSPs(scope.getCompilation(), assign.left(), context,
                                         [&](const ValueSymbol& target, const Expression&, bool isLValue) {
                                             if (isLValue)
                                                 addReads(assign.right(), target);
                                         });
    }
};

const slang::ast::Symbol* namedSymbol(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    const auto* current = &expr;
    while (current->kind == EK::Conversion)
        current = &current->as<slang::ast::ConversionExpression>().operand();
    if (current->kind == EK::NamedValue || current->kind == EK::HierarchicalValue)
        return &current->as<slang::ast::ValueExpressionBase>().symbol;
    return nullptr;
}

// The clock event of each edge-triggered procedural block, chosen like the
// FF classifier does: a clock-named non-reset event, else the first posedge
// non-reset event. Async reset events are never clocks.
// Flop target -> (clock net name, clock edge) for one-clock edge blocks.
using FlopClocks = std::unordered_map<std::string, std::pair<std::string, slang::ast::EdgeKind>>;

void collectClockSymbols(const slang::ast::Scope& scope, std::unordered_set<const slang::ast::Symbol*>& clocks,
                         FlopClocks& flop_clocks) {
    for (auto& member : scope.members()) {
        if (member.kind != slang::ast::SymbolKind::ProceduralBlock)
            continue;
        auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
        if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
            block.procedureKind != slang::ast::ProceduralBlockKind::Always)
            continue;
        auto& body = block.getBody();
        if (body.kind != slang::ast::StatementKind::Timed)
            continue;
        auto& timing = body.as<slang::ast::TimedStatement>().timing;
        std::vector<const slang::ast::SignalEventControl*> events;
        if (timing.kind == slang::ast::TimingControlKind::SignalEvent) {
            events.push_back(&timing.as<slang::ast::SignalEventControl>());
        } else if (timing.kind == slang::ast::TimingControlKind::EventList) {
            for (auto* ev : timing.as<slang::ast::EventListControl>().events)
                if (ev && ev->kind == slang::ast::TimingControlKind::SignalEvent)
                    events.push_back(&ev->as<slang::ast::SignalEventControl>());
        }
        // Pass 0: a clock-like name; pass 1: the first posedge; pass 2: the
        // first edge of any polarity (`always_ff @(negedge c)` has no other
        // candidate, whatever the clock is called).
        const slang::ast::Symbol* clock = nullptr;
        for (const int pass : {0, 1, 2}) {
            for (const auto* ev : events) {
                if (ev->edge != slang::ast::EdgeKind::PosEdge && ev->edge != slang::ast::EdgeKind::NegEdge)
                    continue;
                const auto* sym = namedSymbol(ev->expr);
                if (!sym)
                    continue;
                const std::string name(sym->name);
                if (ClockTreeAnalyzer::isResetName(name) && !ClockTreeAnalyzer::isClockName(name))
                    continue;
                const bool chosen = pass == 0   ? ClockTreeAnalyzer::isClockName(name)
                                    : pass == 1 ? ev->edge == slang::ast::EdgeKind::PosEdge
                                                : true;
                if (chosen) {
                    clock = sym;
                    break;
                }
            }
            if (clock)
                break;
        }
        if (!clock)
            continue;
        clocks.insert(clock);
        slang::ast::EdgeKind edge = slang::ast::EdgeKind::PosEdge;
        for (const auto* ev : events)
            if (namedSymbol(ev->expr) == clock)
                edge = ev->edge;
        std::vector<AssignInfo> infos;
        collectAssignments(body, infos, &block);
        for (auto& info : infos)
            flop_clocks.emplace(info.lhs_name, std::make_pair(std::string(clock->name), edge));
    }
}

void collectLatchTargets(const slang::ast::Scope& scope, std::unordered_set<std::string>& targets) {
    for (auto& member : scope.members()) {
        if (member.kind != slang::ast::SymbolKind::ProceduralBlock)
            continue;
        auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
        if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysLatch)
            continue;
        std::vector<AssignInfo> infos;
        collectAssignments(block.getBody(), infos, &block);
        for (auto& info : infos)
            targets.insert(info.lhs_name);
    }
}

bool isGateExpr(const slang::ast::Expression& expr) {
    const auto* current = &expr;
    while (current->kind == slang::ast::ExpressionKind::Conversion)
        current = &current->as<slang::ast::ConversionExpression>().operand();
    return current->kind == slang::ast::ExpressionKind::BinaryOp;
}

// A clock produced in the same scope by an inverter, or gated by an enable
// that can only change while the clock is low, cannot glitch: a latch output
// (inline latch-based ICG) or a flop on the clock's falling edge. An OR of
// such gated terms is the classic glitch-free clock switch.
bool isGlitchSafeClockExpr(const slang::ast::Expression& rhs, const std::unordered_set<std::string>& latch_targets,
                           const FlopClocks& flop_clocks) {
    using EK = slang::ast::ExpressionKind;
    using BO = slang::ast::BinaryOperator;
    const auto* current = &rhs;
    while (current->kind == EK::Conversion)
        current = &current->as<slang::ast::ConversionExpression>().operand();
    if (current->kind == EK::UnaryOp) {
        const auto& unary = current->as<slang::ast::UnaryExpression>();
        return (unary.op == slang::ast::UnaryOperator::BitwiseNot ||
                unary.op == slang::ast::UnaryOperator::LogicalNot) &&
               namedSymbol(unary.operand());
    }
    if (current->kind != EK::BinaryOp)
        return false;
    const auto& binary = current->as<slang::ast::BinaryExpression>();
    if (binary.op == BO::BinaryOr || binary.op == BO::LogicalOr) {
        auto gatedTerm = [&](const slang::ast::Expression& term) {
            const auto* inner = &term;
            while (inner->kind == EK::Conversion)
                inner = &inner->as<slang::ast::ConversionExpression>().operand();
            if (inner->kind != EK::BinaryOp)
                return false;
            const auto op = inner->as<slang::ast::BinaryExpression>().op;
            return (op == BO::BinaryAnd || op == BO::LogicalAnd) &&
                   isGlitchSafeClockExpr(term, latch_targets, flop_clocks);
        };
        if (gatedTerm(binary.left()) && gatedTerm(binary.right()))
            return true;
    }
    if (binary.op != BO::BinaryAnd && binary.op != BO::LogicalAnd)
        return false;
    const auto* lhs = namedSymbol(binary.left());
    const auto* rhs_sym = namedSymbol(binary.right());
    if (!lhs || !rhs_sym)
        return false;
    auto safeEnable = [&](const slang::ast::Symbol& enable, const slang::ast::Symbol& clock) {
        const std::string name(enable.name);
        if (latch_targets.contains(name))
            return true;
        auto it = flop_clocks.find(name);
        return it != flop_clocks.end() && it->second.first == clock.name &&
               it->second.second == slang::ast::EdgeKind::NegEdge;
    };
    return safeEnable(*lhs, *rhs_sym) || safeEnable(*rhs_sym, *lhs);
}

void scanInstanceForUnsafeClockDrivers(const slang::ast::InstanceSymbol& inst, ClockDatabase& clock_db,
                                       const std::unordered_set<std::string>& safe_mux_cells,
                                       const std::unordered_set<const slang::ast::Symbol*>& selected_muxes) {
    // Build a set of "clock signal names" we are watching for.
    std::unordered_set<std::string> clock_signals;
    for (auto& src : clock_db.sources) {
        if (!src->origin_signal.empty()) {
            std::string leaf = src->origin_signal;
            auto dot = leaf.rfind('.');
            if (dot != std::string::npos)
                leaf = leaf.substr(dot + 1);
            clock_signals.insert(leaf);
            clock_signals.insert(src->origin_signal);
            clock_signals.insert(src->name);
        }
    }

    // Nets that clock a flop in this instance (generate blocks included).
    // A comb driver of such a net is a clock hazard even when the net's
    // name does not look like a clock (`mclk`, `gclk`).
    std::unordered_set<const slang::ast::Symbol*> local_clocks;
    std::unordered_set<std::string> latch_targets;
    FlopClocks flop_clocks;
    forEachScope(inst.body, [&](const slang::ast::Scope& scope) {
        collectClockSymbols(scope, local_clocks, flop_clocks);
        collectLatchTargets(scope, latch_targets);
    });

    // Track wires driven by safe-cell instance outputs so we do NOT flag
    // them even if a continuous assign cosmetically looks like a comb.
    // Catches `BUFGCTRL u_mux (.O(clk_mux), ...);` where clk_mux later
    // drives flops.
    std::unordered_set<std::string> safe_driven_wires;
    std::vector<const slang::ast::InstanceSymbol*> children;
    forEachScope(inst.body, [&](const slang::ast::Scope& scope) {
        for (auto& member : scope.members()) {
            if (member.kind != slang::ast::SymbolKind::Instance)
                continue;
            auto& child = member.as<slang::ast::InstanceSymbol>();
            children.push_back(&child);
            std::string def_name(child.getDefinition().name);
            if (!safe_mux_cells.count(def_name))
                continue;
            for (auto* conn : child.getPortConnections()) {
                if (!conn)
                    continue;
                if (conn->port.kind != slang::ast::SymbolKind::Port)
                    continue;
                auto& port_sym = conn->port.as<slang::ast::PortSymbol>();
                if (port_sym.direction != slang::ast::ArgumentDirection::Out)
                    continue;
                auto* expr = conn->getExpression();
                if (!expr)
                    continue;
                std::string wire;
                if (expr->kind == slang::ast::ExpressionKind::NamedValue) {
                    wire = std::string(expr->as<slang::ast::NamedValueExpression>().symbol.name);
                } else if (expr->kind == slang::ast::ExpressionKind::Assignment) {
                    auto& assign = expr->as<slang::ast::AssignmentExpression>();
                    if (assign.left().kind == slang::ast::ExpressionKind::NamedValue)
                        wire = std::string(assign.left().as<slang::ast::NamedValueExpression>().symbol.name);
                }
                if (!wire.empty())
                    safe_driven_wires.insert(wire);
            }
        }
    });

    // Walk continuous assigns: `assign <clock_lhs> = <comb_rhs>;` and the
    // equivalent net declaration `wire <clock_lhs> = <comb_rhs>;`, in the
    // instance body and its generate blocks.
    forEachScope(inst.body, [&](const slang::ast::Scope& scope) {
        for (auto& member : scope.members()) {
            const auto* continuous = svlens::continuousAssignment(member);
            if (!continuous)
                continue;
            auto& assign = *continuous;
            if (assign.left().kind != slang::ast::ExpressionKind::NamedValue)
                continue;
            const auto& lhs_symbol = assign.left().as<slang::ast::NamedValueExpression>().symbol;
            std::string lhs = std::string(lhs_symbol.name);
            if (safe_driven_wires.count(lhs) || selected_muxes.contains(&member))
                continue;
            const auto& rhs = foldConstantSelects(assign.right(), inst);
            if (!isCombDriverExpr(rhs))
                continue;
            const bool glitch_safe = isGlitchSafeClockExpr(rhs, latch_targets, flop_clocks);
            const bool named_clock = clock_signals.count(lhs) > 0;
            const bool local_clock = local_clocks.contains(&lhs_symbol);
            if (!named_clock && !local_clock)
                continue;
            const std::string lhs_path = lhs_symbol.getHierarchicalPath();
            bool matched = false;
            for (auto& src : clock_db.sources) {
                const bool module_name = lhs_symbol.getParentScope() == &inst.body &&
                                         src->origin_signal.find('.') == std::string::npos &&
                                         (src->origin_signal == lhs || src->name == lhs);
                if (src->origin_signal != lhs_path && !module_name)
                    continue;
                matched = true;
                // Skip SDC-declared clocks: a user that wrote
                // create_generated_clock for this signal asserts it is a
                // properly modelled clock and the synthesis flow will
                // honour it. Same for Primary (top-port) clocks -- if a
                // continuous assign drives a top port that's a degenerate
                // case outside this rule's scope.
                if (src->type == ClockSource::Type::Generated || src->type == ClockSource::Type::Primary)
                    continue;
                // A gate whose enable cannot change while the clock is high
                // (falling-edge flop) is the glitch-free switch structure.
                if (glitch_safe && isGateExpr(rhs))
                    continue;
                src->is_unsafe_comb_clock = true;
            }
            // A local flop clock with no source yet (its name does not look
            // like a clock): register the source the FF classifier would
            // infer for this exact net, marked unsafe. Inverters and inline
            // latch-based gates are glitch-free and stay unflagged.
            if (!matched && local_clock && !glitch_safe) {
                auto src = std::make_unique<ClockSource>();
                src->id = "auto_comb_" + lhs_path;
                src->name = lhs;
                src->type = ClockSource::Type::AutoDetected;
                src->origin_signal = lhs_path;
                src->is_unsafe_comb_clock = true;
                clock_db.addSource(std::move(src));
            }
        }
    });

    // Recurse into child instances, including those inside generate blocks.
    for (const auto* child : children)
        scanInstanceForUnsafeClockDrivers(*child, clock_db, safe_mux_cells, selected_muxes);
}

} // namespace

void ClockTreeAnalyzer::detectUnsafeCombClocks() {
    auto& root = compilation_.getRoot();
    for (auto* inst : root.topInstances) {
        if (!inst) continue;
        scanInstanceForUnsafeClockDrivers(*inst, clock_db_, safe_mux_cells_, selected_clock_muxes_);
    }
}

void ClockTreeAnalyzer::analyze() {
    skipped_sdc_relationship_groups_ = 0;
    // Phase 1a: Identify clock sources
    if (sdc_) {
        importSdcClocks();
    }
    autoDetectClockPorts();

    // Phase 1b: Propagate through hierarchy
    propagateTransparentAliases();
    propagateFromRoot();

    // Phase 1b+: Detect PLL/MMCM outputs, clock dividers, and clock gates
    detectPLLOutputs();
    detectClockDividers();
    detectClockGates();
    propagateGeneratedPeriods();

    // Phase 1c: Register relationships
    if (sdc_) {
        importSdcRelationships();
    }
    inferRelationships();

    // Constraint-setup context for the SDC coverage checks (Clock_info03a).
    clock_db_.sdc_loaded = sdc_.has_value();
    clock_db_.top_input_ports.clear();
    for (const auto* top : compilation_.getRoot().topInstances) {
        if (!top)
            continue;
        for (const auto* port : top->body.getPortList()) {
            if (port && port->kind == slang::ast::SymbolKind::Port &&
                port->as<slang::ast::PortSymbol>().direction == slang::ast::ArgumentDirection::In) {
                // Auto-detected clocks carry either the bare port name or
                // the hierarchical `top.clk2`; record both spellings.
                clock_db_.top_input_ports.insert(std::string(port->name));
                clock_db_.top_input_ports.insert(std::string(top->name) + "." + std::string(port->name));
            }
        }
    }

    // Data-input constraint coverage (Setup_port01) needs the SDC's
    // set_input_delay ports and where each top input port's value goes.
    clock_db_.sdc_input_delay_ports.clear();
    clock_db_.top_input_reach.clear();
    if (sdc_) {
        clock_db_.sdc_input_delay_ports.insert(sdc_->input_delay_ports.begin(), sdc_->input_delay_ports.end());
        for (const auto* top : compilation_.getRoot().topInstances) {
            if (!top)
                continue;
            TopInputReach reach;
            reach.collect(*top);
            for (const auto* port : top->body.getPortList()) {
                if (!port || port->kind != slang::ast::SymbolKind::Port)
                    continue;
                const auto& sym = port->as<slang::ast::PortSymbol>();
                if (sym.direction != slang::ast::ArgumentDirection::In || !sym.internalSymbol)
                    continue;
                reach.propagate(sym, clock_db_);
            }
        }
    }
}

// True when clock source origin `origin` (an SDC target or an RTL path) names
// the flop output `divided_path`: the exact hierarchical path, the bare name
// at the top level, or a netlist-style pin such as `div_reg/Q`.
static bool sdcTargetNames(std::string origin, const std::string& divided_path, const std::string& inst_path,
                           const std::string& leaf) {
    if (origin == divided_path)
        return true;
    if (origin.empty())
        return false;
    std::replace(origin.begin(), origin.end(), '/', '.');
    for (const char* pin : {".Q", ".q", ".QN", ".Z"}) {
        if (origin.size() > std::strlen(pin) && origin.ends_with(pin)) {
            origin.resize(origin.size() - std::strlen(pin));
            break;
        }
    }
    if (origin.ends_with("_reg"))
        origin.resize(origin.size() - 4);
    // Relative SDC names are anchored at the top instance.
    const std::string top = inst_path.substr(0, inst_path.find('.'));
    return origin == divided_path || top + "." + origin == divided_path || (inst_path == top && origin == leaf);
}

// ── Phase 1a: Source identification ──

void ClockTreeAnalyzer::importSdcClocks() {
    for (auto& clk : sdc_->clocks) {
        auto src = std::make_unique<ClockSource>();
        src->id = "sdc_" + clk.name;
        src->name = clk.name;
        src->type = ClockSource::Type::Primary;
        if (clk.period && std::isfinite(*clk.period) && *clk.period > 0)
            src->period_ns = clk.period;
        src->origin_signal = clk.target;
        clock_db_.addSource(std::move(src));
    }

    std::vector<std::pair<ClockSource*, std::string>> generated;
    for (auto& gen : sdc_->generated_clocks) {
        auto src = std::make_unique<ClockSource>();
        src->id = "sdc_gen_" + gen.name;
        src->name = gen.name;
        src->type = ClockSource::Type::Generated;
        src->origin_signal = gen.target;
        src->divide_by = gen.divide_by;
        src->multiply_by = gen.multiply_by;
        src->invert = gen.invert;

        auto* added = clock_db_.addSource(std::move(src));
        generated.emplace_back(added, gen.source_clock);
    }

    // Resolve after all generated sources exist so a child can precede its
    // master in SDC. Ambiguous names, invalid ratios, and master cycles are
    // left unlinked rather than creating a false related-clock relationship.
    std::unordered_map<ClockSource*, ClockSource*> proposed;
    for (const auto& [child, sourceName] : generated) {
        if (sourceName.empty() || child->divide_by <= 0 || child->multiply_by <= 0)
            continue;
        ClockSource* candidate = nullptr;
        bool ambiguous = false;
        for (const auto& source : clock_db_.sources) {
            if (source->name != sourceName && source->origin_signal != sourceName)
                continue;
            if (candidate && candidate != source.get()) {
                ambiguous = true;
                break;
            }
            candidate = source.get();
        }
        if (!ambiguous && candidate)
            proposed[child] = candidate;
    }
    for (const auto& [child, candidate] : proposed) {
        std::unordered_set<ClockSource*> visited;
        ClockSource* current = child;
        ClockSource* terminal = nullptr;
        while (current && visited.insert(current).second) {
            if (auto next = proposed.find(current); next != proposed.end()) {
                current = next->second;
            } else if (current->master) {
                current = current->master;
            } else {
                terminal = current;
                current = nullptr;
            }
        }
        const bool validTerminal =
            terminal && (terminal->type != ClockSource::Type::Generated ||
                         (terminal->period_ns && std::isfinite(*terminal->period_ns) && *terminal->period_ns > 0));
        if (!current && validTerminal)
            child->master = candidate;
    }
}

void ClockTreeAnalyzer::propagateGeneratedPeriods() {
    // Period is timing context, not proof of a stable capture window. Only a
    // finite positive master period and ratio support a derived value.
    for (size_t iteration = 0; iteration < clock_db_.sources.size(); ++iteration) {
        bool changed = false;
        for (const auto& source : clock_db_.sources) {
            if (source->type != ClockSource::Type::Generated || source->period_ns || !source->master ||
                !source->master->period_ns || source->divide_by <= 0 || source->multiply_by <= 0)
                continue;
            const double period = *source->master->period_ns * static_cast<double>(source->divide_by) /
                                  static_cast<double>(source->multiply_by);
            if (std::isfinite(period) && period > 0) {
                source->period_ns = period;
                changed = true;
            }
        }
        if (!changed)
            break;
    }
}

void ClockTreeAnalyzer::autoDetectClockPorts() {
    auto& root = compilation_.getRoot();
    for (auto& member : root.members()) {
        if (member.kind != slang::ast::SymbolKind::Instance)
            continue;

        auto& inst = member.as<slang::ast::InstanceSymbol>();
        for (auto& port_member : inst.body.members()) {
            if (port_member.kind != slang::ast::SymbolKind::Port)
                continue;

            auto& port = port_member.as<slang::ast::PortSymbol>();
            std::string port_name(port.name);

            // Reject reset-shaped names even when they technically
            // match isClockName ("clk_rst_n", "ck_reset_n", etc.).
            // The reset-pattern is the dominant semantic -- treating
            // such a port as a clock source produces phantom domains
            // that suppress real CDC crossings.
            if (isClockName(port_name) && !isResetName(port_name)) {
                // Check if SDC already defined this clock
                bool already_defined = false;
                for (auto& src : clock_db_.sources) {
                    if (src->origin_signal == port_name) {
                        already_defined = true;
                        break;
                    }
                }
                if (!already_defined) {
                    auto src = std::make_unique<ClockSource>();
                    src->id = "auto_" + port_name;
                    src->name = port_name;
                    src->type = ClockSource::Type::AutoDetected;
                    src->origin_signal = port_name;
                    clock_db_.addSource(std::move(src));
                }
            }
        }
    }
}

// ── Phase 1b: Hierarchical propagation ──

// Extract a parent-scope signal path from a port connection expression.
static std::string extractSignalNameFromExpr(const slang::ast::Expression& expr) {
    if (expr.kind == slang::ast::ExpressionKind::NamedValue) {
        auto& named = expr.as<slang::ast::NamedValueExpression>();
        return std::string(named.symbol.name);
    }
    if (expr.kind == slang::ast::ExpressionKind::MemberAccess) {
        auto& member = expr.as<slang::ast::MemberAccessExpression>();
        auto base = extractSignalNameFromExpr(member.value());
        return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
    }
    if (expr.kind == slang::ast::ExpressionKind::Conversion)
        return extractSignalNameFromExpr(expr.as<slang::ast::ConversionExpression>().operand());
    // Output port connections are modeled as Assignment: wire = port_internal
    if (expr.kind == slang::ast::ExpressionKind::Assignment) {
        auto& assign = expr.as<slang::ast::AssignmentExpression>();
        return extractSignalNameFromExpr(assign.left());
    }
    return "";
}

static ClockSource* rootSource(ClockSource* source) {
    std::unordered_set<ClockSource*> visited;
    while (source && source->master) {
        if (!visited.insert(source).second)
            return nullptr;
        source = source->master;
    }
    return source;
}

// Alias edges must use the signal's declaring scope. A reference inside a
// generate block can name a port declared on the enclosing module, while a
// clock net declared inside the block needs its generated path.
static std::string extractSignalPathFromExpr(const slang::ast::Expression& expr, const std::string& scope_path) {
    using EK = slang::ast::ExpressionKind;
    if (expr.kind == EK::NamedValue) {
        const auto& symbol = expr.as<slang::ast::NamedValueExpression>().symbol;
        auto path = symbol.getHierarchicalPath();
        return path.empty() ? scope_path + "." + std::string(symbol.name) : path;
    }
    if (expr.kind == EK::HierarchicalValue)
        return expr.as<slang::ast::HierarchicalValueExpression>().symbol.getHierarchicalPath();
    if (expr.kind == EK::MemberAccess) {
        const auto& member = expr.as<slang::ast::MemberAccessExpression>();
        const auto base = extractSignalPathFromExpr(member.value(), scope_path);
        return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
    }
    if (expr.kind == EK::Conversion)
        return extractSignalPathFromExpr(expr.as<slang::ast::ConversionExpression>().operand(), scope_path);
    if (expr.kind == EK::Assignment)
        return extractSignalPathFromExpr(expr.as<slang::ast::AssignmentExpression>().left(), scope_path);
    return {};
}

static std::string directAliasPathFromExpr(const slang::ast::Expression& expr, const std::string& scope_path) {
    using EK = slang::ast::ExpressionKind;
    if (expr.kind == EK::Conversion) {
        const auto& conversion = expr.as<slang::ast::ConversionExpression>();
        if (!expr.type || !conversion.operand().type ||
            expr.type->getBitWidth() != conversion.operand().type->getBitWidth() ||
            expr.type->isFourState() != conversion.operand().type->isFourState())
            return {};
        return directAliasPathFromExpr(conversion.operand(), scope_path);
    }
    if (expr.kind == EK::Assignment)
        return directAliasPathFromExpr(expr.as<slang::ast::AssignmentExpression>().left(), scope_path);
    if (expr.kind == EK::MemberAccess) {
        const auto& member = expr.as<slang::ast::MemberAccessExpression>();
        auto base = directAliasPathFromExpr(member.value(), scope_path);
        return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
    }
    if (expr.kind == EK::NamedValue || expr.kind == EK::HierarchicalValue) {
        const auto& symbol = expr.as<slang::ast::ValueExpressionBase>().symbol;
        if (symbol.kind == slang::ast::SymbolKind::Parameter || symbol.kind == slang::ast::SymbolKind::TypeParameter ||
            symbol.kind == slang::ast::SymbolKind::EnumValue)
            return {};
        return extractSignalPathFromExpr(expr, scope_path);
    }
    return {};
}

struct SelectedElementPath {
    std::string base;
    std::string bit;
};

static std::optional<SelectedElementPath> selectedIntegralElementPath(const slang::ast::Expression& expr,
                                                                      const std::string& scope_path) {
    using EK = slang::ast::ExpressionKind;
    const slang::ast::Expression* selected = &expr;
    while (selected->kind == EK::Assignment || selected->kind == EK::Conversion) {
        if (selected->kind == EK::Assignment)
            selected = &selected->as<slang::ast::AssignmentExpression>().left();
        else {
            const auto& conversion = selected->as<slang::ast::ConversionExpression>();
            if (!selected->type || !conversion.operand().type ||
                selected->type->getBitWidth() != conversion.operand().type->getBitWidth() ||
                selected->type->isFourState() != conversion.operand().type->isFourState())
                return std::nullopt;
            selected = &conversion.operand();
        }
    }
    if (selected->kind != EK::ElementSelect || !selected->type || !selected->type->isIntegral())
        return std::nullopt;
    const auto& select = selected->as<slang::ast::ElementSelectExpression>();
    const auto* index = select.selector().getConstant();
    if (!select.value().type || !select.value().type->isIntegral() || !select.value().type->hasFixedRange() || !index ||
        !*index || !index->isInteger())
        return std::nullopt;
    const auto value = index->integer().as<int64_t>();
    const auto range = select.value().type->getFixedRange();
    if (!value || *value < range.lower() || *value > range.upper())
        return std::nullopt;
    auto base = extractSignalPathFromExpr(select.value(), scope_path);
    if (base.empty())
        return std::nullopt;
    auto bit = base + "[" + std::to_string(*value) + "]";
    return SelectedElementPath{std::move(base), std::move(bit)};
}

static std::string oneBitInversionSource(const slang::ast::Expression& expr, const std::string& scope_path) {
    using EK = slang::ast::ExpressionKind;
    const slang::ast::Expression* inverted = &expr;
    while (inverted->kind == EK::Conversion) {
        const auto& conversion = inverted->as<slang::ast::ConversionExpression>();
        if (!inverted->type || !conversion.operand().type || inverted->type->getBitWidth() != 1 ||
            conversion.operand().type->getBitWidth() != 1 ||
            inverted->type->isFourState() != conversion.operand().type->isFourState())
            return {};
        inverted = &conversion.operand();
    }
    if (inverted->kind != EK::UnaryOp)
        return {};
    const auto& unary = inverted->as<slang::ast::UnaryExpression>();
    if ((unary.op != slang::ast::UnaryOperator::BitwiseNot && unary.op != slang::ast::UnaryOperator::LogicalNot) ||
        !unary.operand().type || unary.operand().type->getBitWidth() != 1)
        return {};
    auto source = directAliasPathFromExpr(unary.operand(), scope_path);
    if (!source.empty())
        return source;
    if (const auto selected = selectedIntegralElementPath(unary.operand(), scope_path);
        selected && unary.operand().type->getBitWidth() == 1)
        return selected->bit;
    return {};
}

static bool isCompileTimeValue(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    const slang::ast::Expression* current = &expr;
    while (current->kind == EK::Conversion || current->kind == EK::MemberAccess || current->kind == EK::ElementSelect ||
           current->kind == EK::RangeSelect) {
        if (current->kind == EK::Conversion)
            current = &current->as<slang::ast::ConversionExpression>().operand();
        else if (current->kind == EK::MemberAccess)
            current = &current->as<slang::ast::MemberAccessExpression>().value();
        else if (current->kind == EK::ElementSelect)
            current = &current->as<slang::ast::ElementSelectExpression>().value();
        else
            current = &current->as<slang::ast::RangeSelectExpression>().value();
    }
    if (current->kind != EK::NamedValue && current->kind != EK::HierarchicalValue)
        return false;
    const auto& symbol = current->as<slang::ast::ValueExpressionBase>().symbol;
    return symbol.kind == slang::ast::SymbolKind::Parameter || symbol.kind == slang::ast::SymbolKind::TypeParameter ||
           symbol.kind == slang::ast::SymbolKind::EnumValue;
}

static std::vector<std::string> expressionDependencies(const slang::ast::Expression& expr,
                                                       const std::string& scope_path) {
    std::vector<std::string> dependencies;
    auto add = [&](std::string path) {
        if (!path.empty())
            dependencies.push_back(std::move(path));
    };
    auto visitor = slang::ast::makeVisitor(
        [&](auto& self, const slang::ast::ElementSelectExpression& selected) {
            if (const auto path = selectedIntegralElementPath(selected, scope_path);
                path && !isCompileTimeValue(selected))
                add(path->bit);
            else
                self.visitDefault(selected);
        },
        [&](auto& self, const slang::ast::MemberAccessExpression& member) {
            if (!isCompileTimeValue(member)) {
                auto path = extractSignalPathFromExpr(member, scope_path);
                if (!path.empty()) {
                    add(std::move(path));
                    return;
                }
            }
            self.visitDefault(member);
        },
        [&](auto&, const slang::ast::NamedValueExpression& named) {
            if (!isCompileTimeValue(named))
                add(extractSignalPathFromExpr(named, scope_path));
        },
        [&](auto&, const slang::ast::HierarchicalValueExpression& named) {
            if (!isCompileTimeValue(named))
                add(extractSignalPathFromExpr(named, scope_path));
        },
        [&](auto&, const slang::ast::ArbitrarySymbolExpression& symbol) {
            if (symbol.symbol && symbol.symbol->kind != slang::ast::SymbolKind::Parameter &&
                symbol.symbol->kind != slang::ast::SymbolKind::TypeParameter &&
                symbol.symbol->kind != slang::ast::SymbolKind::EnumValue)
                add(symbol.symbol->getHierarchicalPath());
        },
        [&](auto& self, const slang::ast::ConditionalExpression& conditional) {
            if (const auto* known = conditional.knownSide())
                known->visit(self);
            else
                self.visitDefault(conditional);
        });
    expr.visit(visitor);
    std::sort(dependencies.begin(), dependencies.end());
    dependencies.erase(std::unique(dependencies.begin(), dependencies.end()), dependencies.end());
    return dependencies;
}

static const slang::ast::AssignmentExpression* soleUnconditionalAssignment(const slang::ast::Statement& stmt) {
    using SK = slang::ast::StatementKind;
    if (stmt.kind == SK::ExpressionStatement) {
        const auto& expr = stmt.as<slang::ast::ExpressionStatement>().expr;
        return expr.kind == slang::ast::ExpressionKind::Assignment ? &expr.as<slang::ast::AssignmentExpression>()
                                                                   : nullptr;
    }
    if (stmt.kind == SK::Block)
        return soleUnconditionalAssignment(stmt.as<slang::ast::BlockStatement>().body);
    if (stmt.kind == SK::List) {
        const auto& list = stmt.as<slang::ast::StatementList>().list;
        return list.size() == 1 && list[0] ? soleUnconditionalAssignment(*list[0]) : nullptr;
    }
    return nullptr;
}

namespace {

using namespace slang::ast;

const PortSymbol* oneBitPort(const InstanceSymbol& inst, std::string_view name, ArgumentDirection direction) {
    const auto* symbol = inst.body.findPort(name);
    const auto* port = symbol ? symbol->as_if<PortSymbol>() : nullptr;
    return port && port->direction == direction && port->getType().isIntegral() && port->getType().getBitWidth() == 1
               ? port
               : nullptr;
}

// Key by the elaborated port's internal symbol. A pin assertion applies only
// on the receiving side, even when its actual expression also drives siblings.
using CaseValues = std::unordered_map<const Symbol*, std::optional<bool>>;

void mergeCaseValue(CaseValues& values, const Symbol& signal, std::optional<bool> value,
                    std::vector<std::string>& warnings) {
    auto [it, inserted] = values.emplace(&signal, value);
    if (!inserted && it->second && it->second != value) {
        it->second.reset();
        warnings.push_back("conflicting values at " + signal.getHierarchicalPath());
    }
}

CaseValues bindCaseValues(const RootSymbol& root, const std::vector<SdcCaseAnalysis>& constraints,
                          std::vector<std::string>& warnings) {
    CaseValues values;
    for (const auto& constraint : constraints) {
        std::vector<const Symbol*> matches;
        const auto dot = constraint.path.rfind('.');
        const std::string leaf = constraint.path.substr(dot == std::string::npos ? 0 : dot + 1);
        auto match = [&](const InstanceSymbol& inst) {
            if (const auto* port = inst.body.findPort(leaf))
                matches.push_back(port);
        };
        for (const auto* top : root.topInstances) {
            const std::string prefix = std::string(top->name) + ".";
            if (constraint.kind == SdcCaseAnalysis::Target::Port) {
                if (constraint.path == leaf || constraint.path == prefix + leaf)
                    match(*top);
            } else if (dot != std::string::npos) {
                auto matchChild = [&](const std::string& path) {
                    const auto* symbol = root.lookupName(path);
                    if (symbol && symbol->kind == SymbolKind::Instance && symbol != top &&
                        symbol->getHierarchicalPath() == path)
                        match(symbol->as<InstanceSymbol>());
                };
                const auto owner = constraint.path.substr(0, dot);
                matchChild(prefix + owner);
                if (owner.starts_with(prefix))
                    matchChild(owner);
            }
        }
        if (matches.size() != 1) {
            warnings.push_back("expected one port for " + constraint.path + ", found " +
                               std::to_string(matches.size()));
            continue;
        }
        const auto* port = matches.front()->as_if<PortSymbol>();
        if (!port || !port->internalSymbol || port->direction != ArgumentDirection::In ||
            !port->getType().isIntegral() || port->getType().getBitWidth() != 1) {
            warnings.push_back("expected a scalar input at " + constraint.path);
            continue;
        }
        mergeCaseValue(values, *port->internalSymbol, constraint.value, warnings);
    }
    return values;
}

void propagateCaseValue(const PortSymbol& port, const Expression& actual, CaseValues& values,
                        std::vector<std::string>& warnings) {
    if (port.direction != ArgumentDirection::In || !port.internalSymbol || !port.getType().isIntegral() ||
        port.getType().getBitWidth() != 1)
        return;
    if (actual.kind == ExpressionKind::NamedValue) {
        if (auto source = values.find(namedSymbol(actual)); source != values.end())
            mergeCaseValue(values, *port.internalSymbol, source->second, warnings);
    }
    // slang does not cache every constant expression (e.g. ~1'b1).
    // Check the actual before allowing an assertion to override a tie-off.
    if (values.contains(port.internalSymbol)) {
        EvalContext context(port);
        const auto literal = actual.eval(context);
        if (literal && literal.isInteger())
            mergeCaseValue(values, *port.internalSymbol,
                           literal.hasUnknown() ? std::nullopt : std::optional(literal.isTrue()), warnings);
    }
}

const Expression* caseSelectedInput(const AssignmentExpression& assignment, const CaseValues& modes) {
    const auto* mux = assignment.right().as_if<ConditionalExpression>();
    if (!mux || assignment.left().type->getBitWidth() != 1 || mux->conditions.size() != 1)
        return nullptr;
    const auto& condition = mux->conditions.front();
    if (condition.pattern || !condition.expr || condition.expr->kind != ExpressionKind::NamedValue)
        return nullptr;
    const auto select = modes.find(namedSymbol(*condition.expr));
    if (select == modes.end() || !select->second)
        return nullptr;
    return *select->second ? &mux->left() : &mux->right();
}

} // namespace

void ClockTreeAnalyzer::propagateTransparentAliases() {
    // Direct assignments and directed port connections form a clock-alias
    // graph. Compute it before the ordinary top-down walk so a clock-manager
    // output can reach a consumer declared earlier in its parent module.
    // Conditional, arithmetic, and gated expressions are deliberately absent.
    std::unordered_map<std::string, std::vector<std::string>> aliases;
    std::unordered_map<std::string, std::vector<std::string>> root_edges;
    std::unordered_map<std::string, std::vector<std::string>> resetInversions;
    std::unordered_map<std::string, std::vector<std::string>> resetSelectedAliases;
    std::unordered_map<std::string, std::vector<std::string>> resetIndexedFieldAliases;
    std::unordered_map<std::string, ResetMuxInputs> resetMuxInputs;
    clock_db_.reset_driver_exprs.clear();
    std::unordered_set<std::string> resetAssignTargets;
    auto recordResetDriver = [&](const std::string& target, const slang::ast::Expression* rhs,
                                 const slang::ast::Symbol& owner, bool transparent = false) {
        if (target.empty())
            return;
        if (!resetAssignTargets.insert(target).second)
            clock_db_.reset_driver_exprs[target] = {nullptr, &owner};
        else if (!transparent)
            clock_db_.reset_driver_exprs.emplace(target, ResetDriverExpression{rhs, &owner});
    };
    auto addAlias = [&aliases, &root_edges](std::string from, std::string to) {
        if (!from.empty() && !to.empty()) {
            aliases[from].push_back(to);
            root_edges[std::move(from)].push_back(std::move(to));
        }
    };
    auto recordResetInversion = [&](const slang::ast::AssignmentExpression& expr, const std::string& path) {
        if (expr.isNonBlocking() || expr.isCompound() || expr.timingControl || !expr.left().type ||
            expr.left().type->getBitWidth() != 1)
            return;
        auto lhs = directAliasPathFromExpr(expr.left(), path);
        if (lhs.empty())
            return;
        auto source = oneBitInversionSource(expr.right(), path);
        if (!source.empty())
            resetInversions[std::move(source)].push_back(std::move(lhs));
    };

    case_analysis_warnings_.clear();
    selected_clock_muxes_.clear();
    CaseValues modes;
    if (sdc_)
        modes = bindCaseValues(compilation_.getRoot(), sdc_->case_analysis, case_analysis_warnings_);
    // These edges are clock-only. Keep data and reset driver queries on the
    // unconditional directed_aliases graph.
    decltype(aliases) modeAliases;
    auto modeAlias = [&](const std::string& from, const std::string& to) {
        modeAliases[from].push_back(to);
        root_edges[from].push_back(to);
    };
    auto visitScope = [&](auto&& self, const slang::ast::Scope& scope, const std::string& path,
                          const std::string& parent_path, const slang::ast::InstanceSymbol* inst) -> void {
        if (inst && !parent_path.empty()) {
            const std::string definition(inst->getDefinition().name);
            if (definition == "prim_clock_buf" || definition == "prim_generic_clock_buf") {
                addAlias(path + ".clk_i", path + ".clk_o");
            } else if (definition == "prim_clock_mux2" || definition == "prim_generic_clock_mux2") {
                if (oneBitPort(*inst, "clk0_i", slang::ast::ArgumentDirection::In) &&
                    oneBitPort(*inst, "clk1_i", slang::ast::ArgumentDirection::In) &&
                    oneBitPort(*inst, "sel_i", slang::ast::ArgumentDirection::In) &&
                    oneBitPort(*inst, "clk_o", slang::ast::ArgumentDirection::Out)) {
                    resetMuxInputs.emplace(path + ".clk_o",
                                           ResetMuxInputs{path + ".clk0_i", path + ".clk1_i", path + ".sel_i"});
                }
            } else if (definition == "prim_clock_gating" || definition == "prim_generic_clock_gating" ||
                       definition == "prim_clock_gating_sync" || definition == "prim_clock_div") {
                // Gate/divider output shares an origin, not a clock domain.
                // This edge is never added to the transparent alias graph.
                root_edges[path + ".clk_i"].push_back(path + ".clk_o");
            }
            for (auto* conn : inst->getPortConnections()) {
                if (!conn || conn->port.kind != slang::ast::SymbolKind::Port)
                    continue;
                auto* expr = conn->getExpression();
                if (!expr)
                    continue;
                const auto& port = conn->port.as<slang::ast::PortSymbol>();
                if (!modes.empty())
                    propagateCaseValue(port, *expr, modes, case_analysis_warnings_);
                const std::string inner = path + "." + std::string(port.name);
                auto outer = directAliasPathFromExpr(*expr, parent_path);
                const auto selectedBit = outer.empty() && port.getType().getBitWidth() == 1
                                             ? selectedIntegralElementPath(*expr, parent_path)
                                             : std::nullopt;
                if (selectedBit) {
                    if (port.direction == slang::ast::ArgumentDirection::In) {
                        // Keep the aggregate candidate for a vector FF driving
                        // the bit, plus its separate indexed FF candidate.
                        resetSelectedAliases[selectedBit->base].push_back(inner);
                        resetSelectedAliases[selectedBit->bit].push_back(inner);
                    } else if (port.direction == slang::ast::ArgumentDirection::Out) {
                        resetSelectedAliases[inner].push_back(selectedBit->bit);
                    }
                }
                if (outer.empty() && port.direction == slang::ast::ArgumentDirection::In &&
                    port.getType().isIntegral()) {
                    const std::string inversion = !selectedBit && port.getType().getBitWidth() == 1
                                                      ? oneBitInversionSource(*expr, parent_path)
                                                      : std::string{};
                    if (!inversion.empty())
                        resetInversions[inversion].push_back(inner);
                    // Follow tie-offs and bit slices at ports. Keep other
                    // computed actuals outside the continuous-decode model.
                    if (inversion.ends_with(']') || inversion.empty())
                        recordResetDriver(inner, isPureWiring(*expr) || !inversion.empty() ? expr : nullptr, port);
                }
                if (auto mux = resetMuxInputs.find(path + ".clk_o");
                    mux != resetMuxInputs.end() && port.direction == slang::ast::ArgumentDirection::In) {
                    const auto source = !outer.empty() ? outer : selectedBit ? selectedBit->bit : std::string{};
                    const auto dependencies =
                        source.empty() ? expressionDependencies(*expr, parent_path) : std::vector<std::string>{};
                    if (port.name == "clk0_i") {
                        mux->second.input0_source = source;
                        mux->second.input0_dependencies = dependencies;
                    } else if (port.name == "clk1_i") {
                        mux->second.input1_source = source;
                        mux->second.input1_dependencies = dependencies;
                    } else if (port.name == "sel_i") {
                        mux->second.select_source = source;
                        mux->second.select_dependencies = dependencies;
                        const auto* cached = expr->getConstant();
                        if (cached && *cached && cached->isInteger() && !cached->hasUnknown()) {
                            mux->second.selected_input = cached->isTrue();
                        } else if (!cached) {
                            slang::ast::EvalContext context(*inst);
                            const auto value = expr->eval(context);
                            if (value && value.isInteger() && !value.hasUnknown())
                                mux->second.selected_input = value.isTrue();
                        }
                    }
                }
                if (outer.empty())
                    continue;
                auto link = [&](const std::string& suffix, bool indexedResetField = false) {
                    if (port.direction == slang::ast::ArgumentDirection::In) {
                        addAlias(outer + suffix, inner + suffix);
                        if (indexedResetField)
                            resetIndexedFieldAliases[outer + suffix].push_back(inner + suffix);
                    } else if (port.direction == slang::ast::ArgumentDirection::Out) {
                        addAlias(inner + suffix, outer + suffix);
                        if (indexedResetField)
                            resetIndexedFieldAliases[inner + suffix].push_back(outer + suffix);
                    }
                };

                auto linkField = [&](const slang::ast::Symbol& field) {
                    if (field.kind != slang::ast::SymbolKind::Field)
                        return;
                    const std::string fieldName(field.name);
                    const bool resetField = isResetName(fieldName);
                    if (!resetField && !isClockName(fieldName))
                        return;
                    const auto& fieldType = field.as<slang::ast::FieldSymbol>().getType();
                    const bool indexedResetField = resetField && fieldType.isIntegral() && fieldType.hasFixedRange() &&
                                                   fieldType.getBitWidth() > 1 &&
                                                   fieldType.getFixedRange().fullWidth() == fieldType.getBitWidth();
                    link("." + fieldName, indexedResetField);
                };

                const auto& type = port.getType().getCanonicalType();
                if (type.kind == slang::ast::SymbolKind::PackedStructType) {
                    for (const auto& field : type.as<slang::ast::PackedStructType>().members())
                        linkField(field);
                } else if (type.kind == slang::ast::SymbolKind::UnpackedStructType) {
                    for (const auto& field : type.as<slang::ast::UnpackedStructType>().members())
                        linkField(field);
                } else {
                    link("");
                }
            }
            // In the OpenTitan ICG, en_i | test_en_i feeds the low-phase
            // latch. A static high on either input holds the gate open.
            if (!modes.empty() && (definition == "prim_clock_gating" || definition == "prim_generic_clock_gating") &&
                oneBitPort(*inst, "clk_i", slang::ast::ArgumentDirection::In) &&
                oneBitPort(*inst, "clk_o", slang::ast::ArgumentDirection::Out)) {
                auto high = [&](const char* name) {
                    const auto* pin = oneBitPort(*inst, name, slang::ast::ArgumentDirection::In);
                    auto value = pin ? modes.find(pin->internalSymbol) : modes.end();
                    return value != modes.end() && value->second == true;
                };
                if (high("en_i") || high("test_en_i"))
                    modeAlias(path + ".clk_i", path + ".clk_o");
            }
        }

        for (const auto& member : scope.members()) {
            if (const auto* continuous = svlens::continuousAssignment(member)) {
                const auto& expr = *continuous;
                auto lhs = directAliasPathFromExpr(expr.left(), path);
                auto rhs = directAliasPathFromExpr(expr.right(), path);
                if (expr.left().type->isIntegral()) {
                    if (!lhs.empty()) {
                        const auto inversion = oneBitInversionSource(expr.right(), path);
                        const bool transparent = !rhs.empty() || (!inversion.empty() && !inversion.ends_with(']'));
                        recordResetDriver(lhs, &expr.right(), member, transparent);
                    } else {
                        slang::ast::EvalContext context(member);
                        slang::ast::LSPUtilities::expandIndirectLSPs(
                            compilation_, expr.left(), context,
                            [&](const slang::ast::ValueSymbol& target, const slang::ast::Expression&, bool isLValue) {
                                if (isLValue)
                                    recordResetDriver(target.getHierarchicalPath(), nullptr, member);
                            });
                    }
                }
                if (!modes.empty() && !lhs.empty()) {
                    if (const auto* selected = caseSelectedInput(expr, modes)) {
                        auto input = directAliasPathFromExpr(*selected, path);
                        if (!input.empty()) {
                            modeAlias(input, lhs);
                            selected_clock_muxes_.insert(&member);
                        }
                    }
                }
                if (!lhs.empty() && !rhs.empty())
                    addAlias(std::move(rhs), std::move(lhs));
                recordResetInversion(expr, path);
            } else if (member.kind == slang::ast::SymbolKind::ProceduralBlock) {
                const auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
                if (block.procedureKind == slang::ast::ProceduralBlockKind::AlwaysComb) {
                    if (const auto* assignment = soleUnconditionalAssignment(block.getBody()))
                        recordResetInversion(*assignment, path);
                }
            } else if (member.kind == slang::ast::SymbolKind::Instance) {
                const auto& child = member.as<slang::ast::InstanceSymbol>();
                self(self, child.body, path + "." + std::string(child.name), path, &child);
            } else if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
                const auto& block = member.as<slang::ast::GenerateBlockSymbol>();
                if (block.isUninstantiated)
                    continue;
                const std::string name = block.getExternalName();
                self(self, block, name.empty() ? path : path + "." + name, path, nullptr);
            } else if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
                const auto& array = member.as<slang::ast::GenerateBlockArraySymbol>();
                for (const auto* entry : array.entries) {
                    if (!entry || entry->isUninstantiated)
                        continue;
                    self(self, *entry, entry->getHierarchicalPath(), path, nullptr);
                }
            }
        }
    };

    auto& root = compilation_.getRoot();
    std::unordered_map<std::string, std::unordered_set<ClockSource*>> candidates;
    std::deque<std::pair<std::string, ClockSource*>> pending;
    std::vector<std::pair<std::string, ClockSource*>> seeds;
    for (auto* top : root.topInstances) {
        if (!top)
            continue;
        const std::string top_path(top->name);
        visitScope(visitScope, top->body, top_path, "", top);
        std::unordered_set<std::string> top_ports;
        for (const auto& member : top->body.members()) {
            if (member.kind == slang::ast::SymbolKind::Port)
                top_ports.insert(std::string(member.name));
        }
        for (const auto& source : clock_db_.sources) {
            const auto& origin = source->origin_signal;
            if (origin.empty())
                continue;
            std::string path;
            if (source->type == ClockSource::Type::Generated && origin.find('/') != std::string::npos) {
                // SDC get_pins commonly names a child output as
                // `u_gate/clk_o`. Seed that exact pin; its directed output
                // port connection carries the declared clock to the parent
                // signal without a global same-name guess.
                path = origin;
                std::replace(path.begin(), path.end(), '/', '.');
                if (!path.starts_with(top_path + "."))
                    path = top_path + "." + path;
            } else if (origin.find('.') == std::string::npos) {
                if (!top_ports.contains(origin))
                    continue;
                path = top_path + "." + origin;
            } else {
                if (!origin.starts_with(top_path + "."))
                    continue;
                path = origin;
            }
            seeds.emplace_back(path, source.get());
            if (candidates[path].insert(source.get()).second)
                pending.emplace_back(path, source.get());
        }
    }

    while (!pending.empty()) {
        auto [path, source] = std::move(pending.front());
        pending.pop_front();
        for (const auto* graph : {&aliases, &modeAliases}) {
            auto it = graph->find(path);
            if (it == graph->end())
                continue;
            for (const auto& next : it->second)
                if (candidates[next].insert(source).second)
                    pending.emplace_back(next, source);
        }
    }

    // A node reachable from more than one physical source is ambiguous, such
    // as a mux output. Leave it unresolved rather than silently choosing one.
    for (const auto& [path, sources] : candidates) {
        if (sources.size() != 1 || clock_db_.net_by_path.contains(path))
            continue;
        auto net = std::make_unique<ClockNet>();
        net->hier_path = path;
        net->source = *sources.begin();
        clock_db_.addNet(std::move(net));
    }

    std::unordered_map<std::string, std::unordered_set<ClockSource*>> roots;
    pending.clear();
    for (const auto& [path, source] : seeds) {
        auto* root_source = rootSource(source);
        if (!root_source)
            continue;
        if (roots[path].insert(root_source).second)
            pending.emplace_back(path, root_source);
    }
    while (!pending.empty()) {
        auto [path, source] = std::move(pending.front());
        pending.pop_front();
        auto it = root_edges.find(path);
        if (it == root_edges.end())
            continue;
        for (const auto& next : it->second) {
            if (roots[next].insert(source).second)
                pending.emplace_back(next, source);
        }
    }
    for (const auto& [path, sources] : roots) {
        if (sources.size() == 1)
            clock_db_.root_by_path[path] = *sources.begin();
    }
    alias_drivers_.clear();
    port_clock_by_origin_.clear();
    for (const auto* graph : {&aliases, &modeAliases})
        for (const auto& [from, sinks] : *graph)
            for (const auto& to : sinks)
                alias_drivers_[to].push_back(from);
    clock_db_.directed_aliases = std::move(aliases);
    clock_db_.reset_inversions = std::move(resetInversions);
    clock_db_.reset_selected_aliases = std::move(resetSelectedAliases);
    clock_db_.reset_indexed_field_aliases = std::move(resetIndexedFieldAliases);
    clock_db_.reset_mux_inputs = std::move(resetMuxInputs);
}

void ClockTreeAnalyzer::propagateFromRoot() {
    // Build initial net map from known sources at top level
    std::unordered_map<std::string, ClockNet*> top_nets;
    for (auto& src : clock_db_.sources) {
        auto net = std::make_unique<ClockNet>();
        net->hier_path = src->origin_signal;
        net->source = src.get();
        auto* net_ptr = clock_db_.addNet(std::move(net));
        top_nets[src->origin_signal] = net_ptr;
    }

    auto& root = compilation_.getRoot();
    for (auto& member : root.members()) {
        if (member.kind == slang::ast::SymbolKind::Instance) {
            propagateInstance(member.as<slang::ast::InstanceSymbol>(), top_nets);
        }
    }
}

void ClockTreeAnalyzer::propagateInstance(
    const slang::ast::InstanceSymbol& inst,
    const std::unordered_map<std::string, ClockNet*>& parent_nets,
    const std::string& hier_prefix)
{
    std::string inst_path = hier_prefix.empty()
        ? std::string(inst.name)
        : hier_prefix + "." + std::string(inst.name);
    std::unordered_map<std::string, ClockNet*> local_nets;

    auto port_connections = inst.getPortConnections();

    if (port_connections.empty()) {
        // Root-level instance: no port connections from parent.
        // Seed local_nets directly from parent_nets — the port names at the
        // module boundary correspond to top-level clock source names.
        for (auto& [name, net] : parent_nets) {
            local_nets[name] = net;
        }
    } else {
        // Map port connections: resolve the actual expression to find parent clock net
        const auto parent_dot = inst_path.rfind('.');
        const std::string parent_scope =
            parent_dot == std::string::npos ? std::string{} : inst_path.substr(0, parent_dot);
        for (auto* conn : port_connections) {
            if (!conn) continue;

            auto& port = conn->port;
            std::string port_name(port.name);

            ClockNet* parent_clock_net = nullptr;
            std::string actual_signal;
            std::string declared_path;

            // Resolve the actual signal name from the connection expression
            auto* expr = conn->getExpression();
            if (expr) {
                actual_signal = extractSignalNameFromExpr(*expr);
                declared_path = extractSignalPathFromExpr(*expr, parent_scope);
                if (auto known = clock_db_.net_by_path.find(declared_path); known != clock_db_.net_by_path.end())
                    parent_clock_net = known->second;
                if (!actual_signal.empty()) {
                    if (!parent_clock_net) {
                        auto it = parent_nets.find(actual_signal);
                        if (it != parent_nets.end())
                            parent_clock_net = it->second;
                        else if (!parent_scope.empty()) {
                            auto known = clock_db_.net_by_path.find(parent_scope + "." + actual_signal);
                            if (known != clock_db_.net_by_path.end())
                                parent_clock_net = known->second;
                        }
                    }
                }
            }

            // Lazy port-driven clock unification: if the parent
            // expression doesn't have a registered ClockNet but the
            // submodule uses this port in an always_ff sensitivity
            // list, the parent expression IS a clock signal. Auto-
            // register it so the child's FFs share the parent's
            // clock domain. Without this step, parent ports named
            // `cb`, `tck`, `phy_clock`, etc. (which fail the
            // isClockName heuristic) end up as separate domains
            // from the submodule's `clk_i`, creating spurious
            // cross-domain crossings inside what is actually one
            // physical clock.
            if (!parent_clock_net && !actual_signal.empty() &&
                isPortUsedAsClock(inst, port_name)) {
                // Build a scope-qualified key so two physically
                // distinct clocks that happen to share a leaf name
                // in different parent scopes do NOT merge into one
                // ClockSource. parent_scope is `inst_path` with its
                // last segment chopped (the scope in which
                // actual_signal lives, since actual_signal is the
                // parent's expression for this port connection).
                std::string qualified = parent_scope.empty()
                    ? actual_signal
                    : parent_scope + "." + actual_signal;

                // Consumers of one clock that no intermediate level clocks
                // itself (`ip.clk_core_i` -> `u_core.clk_i`, `u_cdc.clk_core_i`)
                // each reach here at a different scope. Share one source
                // among those with the same furthest upstream transparent
                // alias -- port connections and plain assigns, never gates,
                // muxes or dividers -- and reuse a net found on the way. The
                // source keeps the first consumer's path as its identity.
                const std::string start = declared_path.empty() ? qualified : declared_path;
                std::string origin = start;
                const ClockNet* upstream = nullptr;
                for (size_t steps = 0; steps < 64 && !upstream; ++steps) {
                    auto drivers = alias_drivers_.find(origin);
                    if (drivers == alias_drivers_.end() || drivers->second.size() != 1)
                        break;
                    origin = drivers->second.front();
                    if (auto known = clock_db_.net_by_path.find(origin); known != clock_db_.net_by_path.end())
                        upstream = known->second;
                }

                ClockSource* src_ptr = upstream ? upstream->source : nullptr;
                if (!src_ptr && origin != start)
                    if (auto shared = port_clock_by_origin_.find(origin); shared != port_clock_by_origin_.end())
                        src_ptr = shared->second;
                for (auto& s : clock_db_.sources) {
                    if (src_ptr)
                        break;
                    if (s->origin_signal == qualified) {
                        src_ptr = s.get();
                        break;
                    }
                }
                if (!src_ptr) {
                    auto src = std::make_unique<ClockSource>();
                    src->id = "auto_port_" + qualified;
                    src->name = actual_signal;       // human-readable leaf
                    src->type = ClockSource::Type::AutoDetected;
                    src->origin_signal = qualified;  // structural identity
                    src_ptr = clock_db_.addSource(std::move(src));
                }
                if (origin != start)
                    port_clock_by_origin_.emplace(origin, src_ptr);
                auto net = std::make_unique<ClockNet>();
                net->hier_path = qualified;
                net->source = src_ptr;
                if (upstream)
                    net->edge = upstream->edge;
                parent_clock_net = clock_db_.addNet(std::move(net));
            }

            if (parent_clock_net) {
                auto net = std::make_unique<ClockNet>();
                net->hier_path = inst_path + "." + port_name;
                net->source = parent_clock_net->source; // Same source!
                net->edge = parent_clock_net->edge;
                auto* net_ptr = clock_db_.addNet(std::move(net));
                local_nets[port_name] = net_ptr;
            }
        }
    }

    // Collect clocks from always_ff sensitivity lists in this instance
    collectSensitivityClocks(inst, local_nets, inst_path);

    // Recurse into children: regular module instances AND generate
    // blocks. Generate blocks are part of the enclosing module's scope,
    // so they share `local_nets` and any module instance inside them
    // must inherit the parent's clock connections (Finding 4 fix).
    propagateChildren(inst.body, local_nets, inst_path);
}

void ClockTreeAnalyzer::propagateChildren(
    const slang::ast::Scope& scope,
    const std::unordered_map<std::string, ClockNet*>& local_nets,
    const std::string& inst_path)
{
    for (auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::Instance) {
            auto& child = member.as<slang::ast::InstanceSymbol>();
            propagateInstance(child, local_nets, inst_path);
            continue;
        }
        if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
            if (gen.isUninstantiated) continue;
            std::string gen_name = gen.getExternalName();
            std::string gen_path = inst_path;
            if (!gen_name.empty())
                gen_path = inst_path + "." + gen_name;
            propagateChildren(gen, local_nets, gen_path);
            continue;
        }
        if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            auto& arr = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (auto* entry : arr.entries) {
                if (!entry || entry->isUninstantiated) continue;
                propagateChildren(*entry, local_nets, entry->getHierarchicalPath());
            }
        }
    }
}

void ClockTreeAnalyzer::collectSensitivityClocks(
    const slang::ast::InstanceSymbol& inst,
    std::unordered_map<std::string, ClockNet*>& local_nets,
    const std::string& inst_path)
{
    for (auto& member : inst.body.members()) {
        if (member.kind != slang::ast::SymbolKind::ProceduralBlock)
            continue;

        auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
        if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
            block.procedureKind != slang::ast::ProceduralBlockKind::Always)
            continue;

        auto& body = block.getBody();
        if (body.kind != slang::ast::StatementKind::Timed)
            continue;

        auto& timed = body.as<slang::ast::TimedStatement>();
        auto& timing = timed.timing;

        // Extract events from sensitivity list
        std::vector<std::pair<std::string, Edge>> events;

        auto processEvent = [&](const slang::ast::TimingControl& tc) {
            if (tc.kind != slang::ast::TimingControlKind::SignalEvent)
                return;
            auto& sec = tc.as<slang::ast::SignalEventControl>();
            std::string sig_name = extractSignalNameFromExpr(sec.expr);
            if (sig_name.empty()) return;
            Edge edge = (sec.edge == slang::ast::EdgeKind::PosEdge) ?
                Edge::Posedge : Edge::Negedge;
            events.push_back({sig_name, edge});
        };

        if (timing.kind == slang::ast::TimingControlKind::SignalEvent) {
            processEvent(timing);
        } else if (timing.kind == slang::ast::TimingControlKind::EventList) {
            auto& list = timing.as<slang::ast::EventListControl>();
            for (auto* ev : list.events) {
                if (ev) processEvent(*ev);
            }
        }

        // Classify: find the clock signal (not a reset)
        for (auto& [sig_name, edge] : events) {
            bool looks_clock = isClockName(sig_name);
            bool looks_reset = isResetName(sig_name);

            // Skip resets
            if (looks_reset && !looks_clock)
                continue;

            // If this signal is already a known local net, skip
            if (local_nets.count(sig_name))
                continue;
            if (auto known = clock_db_.net_by_path.find(inst_path + "." + sig_name);
                known != clock_db_.net_by_path.end()) {
                local_nets[sig_name] = known->second;
                continue;
            }

            // Check if there's already a source for this clock
            ClockSource* found_source = nullptr;
            for (auto& src : clock_db_.sources) {
                if (src->origin_signal == sig_name || src->name == sig_name) {
                    found_source = src.get();
                    break;
                }
            }

            // If no source found and it looks like a clock, create auto-detected
            if (!found_source && looks_clock) {
                auto src = std::make_unique<ClockSource>();
                src->id = "auto_sens_" + sig_name;
                src->name = sig_name;
                src->type = ClockSource::Type::AutoDetected;
                src->origin_signal = sig_name;
                found_source = clock_db_.addSource(std::move(src));
            }

            if (found_source) {
                auto net = std::make_unique<ClockNet>();
                net->hier_path = inst_path + "." + sig_name;
                net->source = found_source;
                net->edge = edge;
                auto* net_ptr = clock_db_.addNet(std::move(net));
                local_nets[sig_name] = net_ptr;
            }
        }
    }
}

// ── Phase 1b+: PLL/MMCM detection ──

static bool isPLLName(const std::string& name) {
    std::string upper = name;
    std::transform(upper.begin(), upper.end(), upper.begin(),
        [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    for (auto& pat : {"PLL", "MMCM", "DCM", "CLKGEN"}) {
        if (upper.find(pat) != std::string::npos) return true;
    }
    return false;
}

void ClockTreeAnalyzer::detectPLLOutputs() {
    auto& root = compilation_.getRoot();
    for (auto& member : root.members()) {
        if (member.kind != slang::ast::SymbolKind::Instance) continue;
        auto& inst = member.as<slang::ast::InstanceSymbol>();
        detectPLLOutputsInInstance(inst, std::string(inst.name));
    }
}

void ClockTreeAnalyzer::detectPLLOutputsInInstance(
    const slang::ast::InstanceSymbol& inst,
    const std::string& inst_path)
{
    for (auto& member : inst.body.members()) {
        if (member.kind != slang::ast::SymbolKind::Instance) continue;
        auto& child = member.as<slang::ast::InstanceSymbol>();
        std::string child_path = inst_path + "." + std::string(child.name);

        auto& def = child.getDefinition();
        std::string def_name(def.name);

        if (isPLLName(def_name)) {
            // Treat output ports of PLL/MMCM instances as primary clock sources
            for (auto& port_member : child.body.members()) {
                if (port_member.kind != slang::ast::SymbolKind::Port) continue;
                auto& port = port_member.as<slang::ast::PortSymbol>();
                if (port.direction != slang::ast::ArgumentDirection::Out) continue;

                std::string port_name(port.name);
                std::string origin = child_path + "." + port_name;

                // Check if already defined
                bool already_exists = false;
                for (auto& src : clock_db_.sources) {
                    if (src->origin_signal == origin || src->name == port_name) {
                        already_exists = true;
                        break;
                    }
                }
                if (already_exists) continue;

                auto src = std::make_unique<ClockSource>();
                src->id = "pll_" + child_path + "_" + port_name;
                src->name = port_name;
                src->type = ClockSource::Type::Primary;
                src->origin_signal = origin;
                clock_db_.addSource(std::move(src));

                // Create a ClockNet for this output
                auto net = std::make_unique<ClockNet>();
                net->hier_path = origin;
                net->source = clock_db_.sources.back().get();
                clock_db_.addNet(std::move(net));
            }
        }

        // Recurse into children
        detectPLLOutputsInInstance(child, child_path);
    }
}

// ── Phase 1b+: Clock divider detection ──

void ClockTreeAnalyzer::collectUsedClockNames() {
    used_clock_names_.clear();
    auto& root = compilation_.getRoot();
    for (auto* inst : root.topInstances) {
        if (!inst) continue;
        collectUsedClockNamesInInstance(*inst);
    }
}

void ClockTreeAnalyzer::collectUsedClockNamesInInstance(
    const slang::ast::InstanceSymbol& inst)
{
    for (auto& member : inst.body.members()) {
        if (member.kind == slang::ast::SymbolKind::ProceduralBlock) {
            auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
            if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
                block.procedureKind != slang::ast::ProceduralBlockKind::Always)
                continue;

            auto& body = block.getBody();
            if (body.kind != slang::ast::StatementKind::Timed) continue;
            auto& timed = body.as<slang::ast::TimedStatement>();
            auto& timing = timed.timing;

            auto addFromSignalEvent = [&](const slang::ast::TimingControl& tc) {
                if (tc.kind != slang::ast::TimingControlKind::SignalEvent) return;
                auto& sec = tc.as<slang::ast::SignalEventControl>();
                std::string sig = extractSignalNameFromExpr(sec.expr);
                if (!sig.empty()) used_clock_names_.insert(sig);
            };

            if (timing.kind == slang::ast::TimingControlKind::SignalEvent) {
                addFromSignalEvent(timing);
            } else if (timing.kind == slang::ast::TimingControlKind::EventList) {
                auto& list = timing.as<slang::ast::EventListControl>();
                for (auto* ev : list.events) {
                    if (ev) addFromSignalEvent(*ev);
                }
            }
        }

        if (member.kind == slang::ast::SymbolKind::Instance) {
            auto& child = member.as<slang::ast::InstanceSymbol>();
            collectUsedClockNamesInInstance(child);
        }
    }
}

void ClockTreeAnalyzer::detectClockDividers() {
    // Gather structural evidence first: every name that appears on the
    // clock side of an always_ff sensitivity list in the design. A toggle
    // register is only promoted to a generated clock if the register's
    // name is in this set (Finding 1 guard -- otherwise every pulse-sync
    // toggle register is spuriously reclassified as a "div2" clock, which
    // then trips Ac_cdc09 "clock as data" cautions).
    collectUsedClockNames();

    auto& root = compilation_.getRoot();
    for (auto& member : root.members()) {
        if (member.kind != slang::ast::SymbolKind::Instance) continue;
        auto& inst = member.as<slang::ast::InstanceSymbol>();
        detectClockDividersInInstance(inst, std::string(inst.name));
    }
}

void ClockTreeAnalyzer::detectClockDividersInInstance(
    const slang::ast::InstanceSymbol& inst,
    const std::string& inst_path)
{
    for (auto& member : inst.body.members()) {
        if (member.kind == slang::ast::SymbolKind::ProceduralBlock) {
            auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
            if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
                block.procedureKind != slang::ast::ProceduralBlockKind::Always)
                continue;

            auto& body = block.getBody();
            if (body.kind != slang::ast::StatementKind::Timed) continue;
            auto& timed = body.as<slang::ast::TimedStatement>();

            // Extract the clock signal from sensitivity list
            std::string clock_name;
            std::string reset_name;
            bool reset_active_low = false;
            auto& timing = timed.timing;
            if (timing.kind == slang::ast::TimingControlKind::SignalEvent) {
                auto& sec = timing.as<slang::ast::SignalEventControl>();
                clock_name = extractSignalNameFromExpr(sec.expr);
            } else if (timing.kind == slang::ast::TimingControlKind::EventList) {
                auto& list = timing.as<slang::ast::EventListControl>();
                for (auto* ev : list.events) {
                    if (!ev || ev->kind != slang::ast::TimingControlKind::SignalEvent)
                        continue;
                    auto& sec = ev->as<slang::ast::SignalEventControl>();
                    std::string sig = extractSignalNameFromExpr(sec.expr);
                    if (isResetName(sig)) {
                        if (sec.edge == slang::ast::EdgeKind::NegEdge || sec.edge == slang::ast::EdgeKind::PosEdge) {
                            reset_name = sig;
                            reset_active_low = sec.edge == slang::ast::EdgeKind::NegEdge;
                        }
                    } else if (isClockName(sig)) {
                        clock_name = sig;
                    }
                }
            }

            if (clock_name.empty()) continue;

            // Look for toggle pattern: q <= ~q or q <= !q
            // Walk the inner statement for assignments where LHS == ~RHS
            checkTogglePattern(timed.stmt, clock_name, inst_path, reset_name, reset_active_low);
        }

        // Recurse into child instances
        if (member.kind == slang::ast::SymbolKind::Instance) {
            auto& child = member.as<slang::ast::InstanceSymbol>();
            std::string child_path = inst_path + "." + std::string(child.name);
            detectClockDividersInInstance(child, child_path);
        }
    }
}

// Accept a reset branch only when it assigns a literal to one signal. A
// reset-looking condition without a matching asynchronous reset event is not
// enough to characterize the following toggle as a fixed divider.
static std::string resetLiteralTarget(const slang::ast::Statement& stmt) {
    using SK = slang::ast::StatementKind;
    using EK = slang::ast::ExpressionKind;
    if (stmt.kind == SK::Block)
        return resetLiteralTarget(stmt.as<slang::ast::BlockStatement>().body);
    if (stmt.kind == SK::List) {
        const auto& list = stmt.as<slang::ast::StatementList>().list;
        return list.size() == 1 && list.front() ? resetLiteralTarget(*list.front()) : std::string{};
    }
    if (stmt.kind != SK::ExpressionStatement)
        return {};
    const auto& expr = stmt.as<slang::ast::ExpressionStatement>().expr;
    if (expr.kind != EK::Assignment)
        return {};
    const auto& assignment = expr.as<slang::ast::AssignmentExpression>();
    auto* rhs = &assignment.right();
    while (rhs->kind == EK::Conversion)
        rhs = &rhs->as<slang::ast::ConversionExpression>().operand();
    if (rhs->kind != EK::IntegerLiteral && rhs->kind != EK::UnbasedUnsizedIntegerLiteral)
        return {};
    return extractSignalNameFromExpr(assignment.left());
}

void ClockTreeAnalyzer::checkTogglePattern(const slang::ast::Statement& stmt, const std::string& clock_name,
                                           const std::string& inst_path, const std::string& reset_name,
                                           bool reset_active_low, const std::string& expected_lhs) {
    using SK = slang::ast::StatementKind;
    using EK = slang::ast::ExpressionKind;

    switch (stmt.kind) {
        case SK::ExpressionStatement: {
            auto& exprStmt = stmt.as<slang::ast::ExpressionStatement>();
            auto& expr = exprStmt.expr;
            if (expr.kind != EK::Assignment) break;

            auto& assign = expr.as<slang::ast::AssignmentExpression>();
            std::string lhs = extractSignalNameFromExpr(assign.left());
            if (lhs.empty() || (!expected_lhs.empty() && lhs != expected_lhs))
                break;

            // Check RHS is ~lhs (unary not/bitwise not)
            auto* rhs = &assign.right();
            // Skip conversions
            while (rhs->kind == EK::Conversion)
                rhs = &rhs->as<slang::ast::ConversionExpression>().operand();

            if (rhs->kind == EK::UnaryOp) {
                auto& unary = rhs->as<slang::ast::UnaryExpression>();
                if (unary.op == slang::ast::UnaryOperator::BitwiseNot ||
                    unary.op == slang::ast::UnaryOperator::LogicalNot) {
                    std::string rhs_name = extractSignalNameFromExpr(unary.operand());
                    if (rhs_name == lhs) {
                        // Toggle pattern found: lhs <= ~lhs.
                        // Promote to generated clock only when at least
                        // one of these holds:
                        //   (a) `lhs` actually drives a clock port
                        //       somewhere in the design (structural
                        //       evidence), or
                        //   (b) `lhs` looks like a clock by naming
                        //       convention (e.g. "clk_div2").
                        // Without this guard, every pulse-sync toggle
                        // register -- which names don't start with clk --
                        // ended up registered as a phantom "_div2" clock
                        // and then drove spurious Ac_cdc09 cautions.
                        const bool used_as_clock = used_clock_names_.count(lhs) > 0;
                        const bool looks_like_clock = isClockName(lhs);
                        if (!used_as_clock && !looks_like_clock) {
                            break;
                        }
                        // Create a generated clock source with divide_by 2
                        ClockSource* master_src = nullptr;
                        if (auto net = clock_db_.net_by_path.find(inst_path + "." + clock_name);
                            net != clock_db_.net_by_path.end()) {
                            master_src = net->second->source;
                        }
                        if (!master_src) {
                            bool ambiguous = false;
                            for (const auto& src : clock_db_.sources) {
                                if (src->origin_signal != clock_name && src->name != clock_name)
                                    continue;
                                if (master_src && master_src != src.get()) {
                                    ambiguous = true;
                                    break;
                                }
                                master_src = src.get();
                            }
                            if (ambiguous)
                                master_src = nullptr;
                        }

                        const std::string divided_path = inst_path + "." + lhs;
                        ClockSource* divided_src = nullptr;
                        for (const auto& src : clock_db_.sources) {
                            if (!sdcTargetNames(src->origin_signal, divided_path, inst_path, lhs))
                                continue;
                            if (!divided_src || src->type == ClockSource::Type::Generated)
                                divided_src = src.get();
                            if (src->type == ClockSource::Type::Generated)
                                break;
                        }
                        if (divided_src && divided_src->type != ClockSource::Type::AutoDetected) {
                            // An SDC create_generated_clock already declares
                            // this divider: bind the flop net to it instead of
                            // inferring a duplicate domain.
                            if (!clock_db_.net_by_path.contains(divided_path)) {
                                auto net = std::make_unique<ClockNet>();
                                net->hier_path = divided_path;
                                net->source = divided_src;
                                net->is_gated = false;
                                clock_db_.addNet(std::move(net));
                            }
                            break;
                        }
                        if (master_src == divided_src)
                            master_src = nullptr;

                        // A consumer may have lazily registered this net as
                        // AutoDetected before the toggle FF was visited.
                        // Promote that exact source so there is no phantom
                        // duplicate domain or global same-name collision.
                        if (divided_src) {
                            divided_src->type = ClockSource::Type::Generated;
                            divided_src->master = master_src;
                            divided_src->divide_by = 2;
                            divided_src->inferred_divider = true;
                            break;
                        }

                        auto src = std::make_unique<ClockSource>();
                        src->id = "divider_" + divided_path;
                        src->name = lhs + "_div2";
                        src->type = ClockSource::Type::Generated;
                        src->origin_signal = divided_path;
                        src->master = master_src;
                        src->divide_by = 2;
                        src->inferred_divider = true;
                        clock_db_.addSource(std::move(src));

                        // Create a ClockNet for the divided clock
                        auto net = std::make_unique<ClockNet>();
                        net->hier_path = divided_path;
                        net->source = clock_db_.sources.back().get();
                        net->is_gated = false;
                        clock_db_.addNet(std::move(net));
                    }
                }
            }
            break;
        }
        case SK::Block: {
            auto& block = stmt.as<slang::ast::BlockStatement>();
            checkTogglePattern(block.body, clock_name, inst_path, reset_name, reset_active_low, expected_lhs);
            break;
        }
        case SK::List: {
            auto& list = stmt.as<slang::ast::StatementList>();
            // Multiple updates can change edge spacing; recognize only one
            // update or one reset branch followed by the toggle below.
            if (list.list.size() == 1 && list.list.front())
                checkTogglePattern(*list.list.front(), clock_name, inst_path, reset_name, reset_active_low,
                                   expected_lhs);
            break;
        }
        case SK::Conditional: {
            const auto& cond = stmt.as<slang::ast::ConditionalStatement>();
            if (reset_name.empty() || cond.conditions.size() != 1 || cond.conditions.front().pattern || !cond.ifFalse)
                break;
            const slang::ast::Expression* condition = cond.conditions.front().expr;
            while (condition->kind == EK::Conversion)
                condition = &condition->as<slang::ast::ConversionExpression>().operand();
            bool negated = false;
            if (condition->kind == EK::UnaryOp) {
                const auto& unary = condition->as<slang::ast::UnaryExpression>();
                if (unary.op == slang::ast::UnaryOperator::LogicalNot) {
                    negated = true;
                    condition = &unary.operand();
                }
            }
            if (extractSignalNameFromExpr(*condition) != reset_name || negated != reset_active_low)
                break;
            const std::string reset_target = resetLiteralTarget(cond.ifTrue);
            if (!reset_target.empty())
                checkTogglePattern(*cond.ifFalse, clock_name, inst_path, {}, false, reset_target);
            break;
        }
        default: break;
    }
}

// ── Phase 1b+: Clock gate (ICG) detection ──

// Forward declaration — defined in Helpers section below
static bool matchWordBoundary(const std::string& lower, const char* pattern);

static bool isICGName(const std::string& name) {
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    // Specific patterns — word-boundary matching to avoid false positives
    for (auto& pat : {"icg", "clkgate", "clock_gate", "clk_gate"}) {
        if (matchWordBoundary(lower, pat)) return true;
    }
    // "cg" only as standalone word boundary (not substring of codec_gen, cfg, etc.)
    if (matchWordBoundary(lower, "cg")) return true;
    return false;
}

void ClockTreeAnalyzer::detectClockGates() {
    auto& root = compilation_.getRoot();
    for (auto& member : root.members()) {
        if (member.kind != slang::ast::SymbolKind::Instance) continue;
        auto& inst = member.as<slang::ast::InstanceSymbol>();
        detectClockGatesInInstance(inst, std::string(inst.name));
    }
}

void ClockTreeAnalyzer::detectClockGatesInInstance(
    const slang::ast::InstanceSymbol& inst,
    const std::string& inst_path)
{
    for (auto& member : inst.body.members()) {
        if (member.kind != slang::ast::SymbolKind::Instance) continue;
        auto& child = member.as<slang::ast::InstanceSymbol>();
        std::string child_path = inst_path + "." + std::string(child.name);

        // Check definition name for ICG patterns
        auto& def = child.getDefinition();
        std::string def_name(def.name);

        if (isICGName(def_name)) {
            // Find the clock output port and mark its net as gated
            std::string enable_signal;
            std::string clock_out_signal;

            for (auto* conn : child.getPortConnections()) {
                if (!conn) continue;
                std::string port_name(conn->port.name);
                std::string lower_port = port_name;
                std::transform(lower_port.begin(), lower_port.end(),
                               lower_port.begin(),
                    [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

                auto* expr = conn->getExpression();
                std::string actual;
                if (expr) actual = extractSignalNameFromExpr(*expr);

                if (lower_port.find("en") != std::string::npos && !actual.empty())
                    enable_signal = actual;
                if ((lower_port.find("clk") != std::string::npos ||
                     lower_port.find("ck") != std::string::npos) &&
                    lower_port.find("out") != std::string::npos &&
                    !actual.empty())
                    clock_out_signal = actual;
                // Also match Q or GCLK output patterns
                if ((lower_port == "q" || lower_port == "gclk" ||
                     lower_port == "clk_out" || lower_port == "eclk") &&
                    !actual.empty())
                    clock_out_signal = actual;
            }

            // Mark the exact output net as gated. A substring search would
            // mark unrelated sibling clocks with the same leaf name.
            if (!clock_out_signal.empty()) {
                const std::string output_path = inst_path + "." + clock_out_signal;
                if (auto existing = clock_db_.net_by_path.find(output_path); existing != clock_db_.net_by_path.end()) {
                    existing->second->is_gated = true;
                    existing->second->gate_enable = enable_signal;
                    detectClockGatesInInstance(child, child_path);
                    continue;
                }
                // No explicit generated-clock net was found for this output.
                auto net = std::make_unique<ClockNet>();
                net->hier_path = output_path;
                net->source = nullptr;
                net->is_gated = true;
                net->gate_enable = enable_signal;
                // Try to find the source from input clock port
                for (auto* conn : child.getPortConnections()) {
                    if (!conn) continue;
                    std::string port_name(conn->port.name);
                    std::string lower_port = port_name;
                    std::transform(lower_port.begin(), lower_port.end(),
                                   lower_port.begin(),
                        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if ((lower_port.find("clk") != std::string::npos ||
                         lower_port.find("ck") != std::string::npos) &&
                        lower_port.find("out") == std::string::npos &&
                        lower_port != "q" && lower_port != "gclk" &&
                        lower_port != "eclk") {
                        auto* expr = conn->getExpression();
                        if (expr) {
                            std::string in_clk = extractSignalNameFromExpr(*expr);
                            if (auto known = clock_db_.net_by_path.find(inst_path + "." + in_clk);
                                known != clock_db_.net_by_path.end()) {
                                net->source = known->second->source;
                                break;
                            }
                            for (auto& src : clock_db_.sources) {
                                if (src->origin_signal == in_clk ||
                                    src->name == in_clk) {
                                    net->source = src.get();
                                    break;
                                }
                            }
                        }
                        break;
                    }
                }
                clock_db_.addNet(std::move(net));
            }
        }

        // Recurse
        detectClockGatesInInstance(child, child_path);
    }
}

// ── Phase 1c: Relationship registration ──

void ClockTreeAnalyzer::importSdcRelationships() {
    auto uniqueSource = [&](const std::string& name) -> ClockSource* {
        ClockSource* found = nullptr;
        for (const auto& source : clock_db_.sources) {
            if (source->name != name)
                continue;
            if (found)
                return nullptr;
            found = source.get();
        }
        return found;
    };
    auto descendsFrom = [](ClockSource* source, ClockSource* ancestor) {
        std::unordered_set<ClockSource*> seen;
        bool foundAncestor = false;
        for (auto* master = source->master; master; master = master->master) {
            if (!seen.insert(master).second)
                return false;
            if (master == ancestor)
                foundAncestor = true;
        }
        return foundAncestor;
    };

    for (const auto& group : sdc_->clock_groups) {
        DomainRelationship::Type rel_type;
        switch (group.type) {
            case SdcClockGroup::Type::Asynchronous:
                rel_type = DomainRelationship::Type::Asynchronous; break;
            case SdcClockGroup::Type::Exclusive:
                rel_type = DomainRelationship::Type::PhysicallyExclusive; break;
            case SdcClockGroup::Type::LogicallyExclusive:
                rel_type = DomainRelationship::Type::LogicallyExclusive; break;
        }

        // Resolve each declared clock once and expand only proven master
        // chains. Missing or duplicate names and overlapping clock groups
        // must not create a partially guessed relationship.
        std::vector<std::unordered_set<ClockSource*>> sourceGroups;
        std::unordered_set<ClockSource*> assigned;
        bool valid = true;
        for (size_t i = 0; i < group.groups.size(); ++i) {
            std::unordered_set<ClockSource*> members;
            for (const auto& name : group.groups[i]) {
                auto* root = uniqueSource(name);
                if (!root) {
                    valid = false;
                    break;
                }
                members.insert(root);
                if (i < group.include_generated.size() && group.include_generated[i]) {
                    for (const auto& source : clock_db_.sources) {
                        if (source->type == ClockSource::Type::Generated && descendsFrom(source.get(), root))
                            members.insert(source.get());
                    }
                }
            }
            if (!valid || members.empty())
                break;
            for (auto* source : members)
                if (!assigned.insert(source).second)
                    valid = false;
            sourceGroups.push_back(std::move(members));
            if (!valid)
                break;
        }
        if (!valid || sourceGroups.empty()) {
            ++skipped_sdc_relationship_groups_;
            continue;
        }

        // A single explicit group is exclusive/asynchronous to every clock
        // not selected into that group, including generated clocks unless
        // -include_generated_clocks selected them above.
        if (sourceGroups.size() == 1) {
            std::unordered_set<ClockSource*> other;
            for (const auto& source : clock_db_.sources)
                if (!assigned.contains(source.get()))
                    other.insert(source.get());
            if (!other.empty())
                sourceGroups.push_back(std::move(other));
        }

        for (size_t i = 0; i < sourceGroups.size(); ++i) {
            for (size_t j = i + 1; j < sourceGroups.size(); ++j) {
                for (auto* sourceA : sourceGroups[i]) {
                    for (auto* sourceB : sourceGroups[j])
                        clock_db_.relationships.push_back({sourceA, sourceB, rel_type, /*sdc_declared=*/true});
                }
            }
        }
    }
}

void ClockTreeAnalyzer::inferRelationships() {
    // For sources sharing a master: mark as Divided
    // For unrelated auto-detected sources: conservatively mark as Asynchronous
    for (size_t i = 0; i < clock_db_.sources.size(); i++) {
        for (size_t j = i + 1; j < clock_db_.sources.size(); j++) {
            auto* a = clock_db_.sources[i].get();
            auto* b = clock_db_.sources[j].get();

            // Skip if relationship already defined (e.g., from SDC)
            bool already_defined = false;
            for (auto& rel : clock_db_.relationships) {
                if ((rel.a == a && rel.b == b) || (rel.a == b && rel.b == a)) {
                    already_defined = true;
                    break;
                }
            }
            if (already_defined) continue;

            // Check if they share a common root source
            auto* rootA = rootSource(a);
            auto* rootB = rootSource(b);

            if (rootA && rootA == rootB) {
                // Same root → divided/related
                clock_db_.relationships.push_back(
                    {a, b, DomainRelationship::Type::Divided});
            } else {
                // Different root sources → assume async
                clock_db_.relationships.push_back(
                    {a, b, DomainRelationship::Type::Asynchronous});
            }
        }
    }
}

// ── Helpers ──

// Check for pattern at word boundaries (start-of-string or '_', end-of-string or '_')
static bool matchWordBoundary(const std::string& lower, const char* pattern) {
    size_t plen = std::strlen(pattern);
    auto pos = lower.find(pattern);
    while (pos != std::string::npos) {
        size_t end = pos + plen;
        bool start_ok = (pos == 0 || lower[pos - 1] == '_');
        bool end_ok = (end == lower.size() || lower[end] == '_');
        if (start_ok && end_ok) return true;
        pos = lower.find(pattern, pos + 1);
    }
    return false;
}

// Recursively scan a scope (instance body, generate block, generate
// block array entry) for any AlwaysFF block whose sensitivity list
// references `port_name` with a clock edge. Used by
// isPortUsedAsClock so that genvar-wrapped synchronizers like
// `for (genvar i...) begin sync_shift u_sync (.clk_i(...)); end`
// still surface their inner clock edge to the parent's port-driven
// unification logic.
static bool scopeUsesPortAsClock(const slang::ast::Scope& scope,
                                 const std::string& port_name) {
    for (auto& member : scope.members()) {
        if (member.kind == slang::ast::SymbolKind::ProceduralBlock) {
            auto& block = member.as<slang::ast::ProceduralBlockSymbol>();
            if (block.procedureKind !=
                slang::ast::ProceduralBlockKind::AlwaysFF)
                continue;
            auto& body = block.getBody();
            if (body.kind != slang::ast::StatementKind::Timed) continue;
            auto& timed = body.as<slang::ast::TimedStatement>();
            auto& timing = timed.timing;
            auto check_event = [&](const slang::ast::TimingControl& tc) -> bool {
                if (tc.kind != slang::ast::TimingControlKind::SignalEvent)
                    return false;
                auto& sec = tc.as<slang::ast::SignalEventControl>();
                if (extractSignalNameFromExpr(sec.expr) != port_name)
                    return false;
                return sec.edge == slang::ast::EdgeKind::PosEdge ||
                       sec.edge == slang::ast::EdgeKind::NegEdge;
            };
            if (timing.kind == slang::ast::TimingControlKind::SignalEvent) {
                if (check_event(timing)) return true;
            } else if (timing.kind ==
                       slang::ast::TimingControlKind::EventList) {
                auto& list = timing.as<slang::ast::EventListControl>();
                for (auto* ev : list.events) {
                    if (ev && check_event(*ev)) return true;
                }
            }
            continue;
        }
        // Recurse into generate blocks (single + array). The
        // canonical pulp/cdc_fifo_gray pattern wraps sync.sv inside
        // a `for (genvar i...) begin : g_sync ... end`.
        if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
            if (gen.isUninstantiated) continue;
            if (scopeUsesPortAsClock(gen, port_name)) return true;
        }
        if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            auto& arr = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (auto* entry : arr.entries) {
                if (!entry || entry->isUninstantiated) continue;
                if (scopeUsesPortAsClock(*entry, port_name)) return true;
            }
        }
    }
    return false;
}

bool ClockTreeAnalyzer::isPortUsedAsClock(
    const slang::ast::InstanceSymbol& inst,
    const std::string& port_name)
{
    // Reject reset-named ports outright. async resets (`negedge
    // rst_n` / `negedge rst_ni`) appear in the sensitivity list
    // exactly the same way clocks do, but they are NOT clocks --
    // treating them as such would auto-register the reset signal
    // as a ClockSource and leak phantom domains.
    if (isResetName(port_name)) return false;
    return scopeUsesPortAsClock(inst.body, port_name);
}

bool ClockTreeAnalyzer::isClockName(const std::string& name) {
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (auto& pattern : {"clk", "clock", "ck"}) {
        if (matchWordBoundary(lower, pattern)) return true;
    }
    return false;
}

bool ClockTreeAnalyzer::isResetName(const std::string& name) {
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    // Check longer patterns first to match correctly (rst_n before rst)
    for (auto& pattern : {"reset", "rstn", "rst_n", "rst"}) {
        if (matchWordBoundary(lower, pattern)) return true;
    }
    return false;
}

} // namespace sv_cdccheck
