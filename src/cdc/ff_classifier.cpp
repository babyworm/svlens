#include "bit_model.h"
#include "clock_rules.h"
#include "instance_members.h"
#include "constant_branch.h"
#include "continuous_drivers.h"
#include "slice_writers.h"
#include "sv-cdccheck/ff_classifier.h"
#include "sv-cdccheck/clock_tree.h"
#include "sv-cdccheck/ast_utils.h"

#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/types/Type.h"
#include "slang/ast/symbols/AttributeSymbol.h"
#include "slang/ast/TimingControl.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/expressions/CallExpression.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/symbols/SubroutineSymbols.h"
#include "slang/ast/Expression.h"
#include "slang/ast/Statement.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/statements/LoopStatements.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/SemanticFacts.h"
#include "slang/ast/ASTVisitor.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace sv_cdccheck {

FFClassifier::FFClassifier(slang::ast::Compilation& compilation,
                           ClockDatabase& clock_db)
    : compilation_(compilation), clock_db_(clock_db) {}

// Information extracted from one SignalEventControl
struct EventInfo {
    const slang::ast::Expression* signal = nullptr;
    std::string signal_name;
    std::string signal_path;
    bool by_path = false; // the event names it by a path, such as bus.clk
    bool is_posedge = false;
    bool is_negedge = false;
    const slang::ast::Expression* enable = nullptr; // its `iff`
};

std::string eventSignalPath(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    if (const auto* inside = modportValue(expr))
        return eventSignalPath(*inside);
    if (const auto* signal = namedSignal(expr))
        return signal->getHierarchicalPath();
    if (expr.kind == EK::MemberAccess) {
        const auto& member = expr.as<slang::ast::MemberAccessExpression>();
        const auto base = eventSignalPath(member.value());
        return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
    }
    if (expr.kind == EK::ElementSelect) {
        const auto& value = expr.as<slang::ast::ElementSelectExpression>().value();
        if (auto index = selectedIndices(expr, value)) {
            auto base = eventSignalPath(value);
            if (!base.empty())
                return base + "[" + std::to_string(index->left) + "]";
        }
    }
    if (expr.kind == EK::Conversion)
        return eventSignalPath(expr.as<slang::ast::ConversionExpression>().operand());
    return {};
}

// Report labels such as mem[addr] distinguish write ports, but an SVA
// module must resolve the memory and address in their declaration scopes.
// Keep fields after the row select and ignore per-byte loop indices.
static std::string dynamicWriterPath(const slang::ast::Expression& target) {
    using namespace slang::ast;
    if (const auto* field = target.as_if<MemberAccessExpression>()) {
        const auto base = dynamicWriterPath(field->value());
        return base.empty() ? std::string{} : base + "." + std::string(field->member.name);
    }
    if (const auto* slice = target.as_if<RangeSelectExpression>())
        return dynamicWriterPath(slice->value());
    const auto* select = target.as_if<ElementSelectExpression>();
    if (!select)
        return {};
    const auto base = eventSignalPath(select->value());
    if (base.empty() || select->selector().getConstant())
        return dynamicWriterPath(select->value());

    // A procedural temporary has no usable path in the assertion module.
    bool visible = true;
    select->selector().visit(makeVisitor([&](auto&, const NamedValueExpression& ref) {
        const auto* scope = ref.symbol.getParentScope();
        visible &= scope && (scope->asSymbol().kind == SymbolKind::InstanceBody ||
                             scope->asSymbol().kind == SymbolKind::GenerateBlock);
    }));
    const auto address = eventSignalPath(select->selector());
    return visible && !address.empty() ? base + "[" + address + "]" : std::string{};
}

// A variable byte within bank[0] still writes a fixed register.
static bool dynamicRow(const slang::ast::Expression* target) {
    using namespace slang::ast;
    while (target->kind == ExpressionKind::RangeSelect || target->kind == ExpressionKind::ElementSelect) {
        const auto& base = selectedBase(*target);
        if (base.type->isUnpackedArray())
            return target->kind == ExpressionKind::ElementSelect && !selectedIndices(*target, base);
        target = &base;
    }
    return false;
}

// Whether `target` is a field of a struct or a part of one.
static bool inField(const slang::ast::Expression& target) {
    using EK = slang::ast::ExpressionKind;
    const bool select = target.kind == EK::ElementSelect || target.kind == EK::RangeSelect;
    return select ? inField(selectedBase(target)) : target.kind == EK::MemberAccess;
}

// Parse a single SignalEventControl into EventInfo
static EventInfo parseSignalEvent(const slang::ast::SignalEventControl& event, const slang::ast::Scope& scope) {
    using slang::ast::EdgeKind;
    EventInfo info;
    bool inverted = false;
    const auto* home = &scope;
    const auto& sec = clock_detail::clockEvent(event, &home);
    const auto& signal = clock_detail::eventSignal(sec.expr, inverted, &home);
    info.signal = &signal;
    info.signal_path = eventSignalPath(signal);
    info.by_path = namedByPath(signal) || clock_detail::isOutside(signal, scope);
    info.signal_name =
        info.by_path ? info.signal_path.substr(info.signal_path.rfind('.') + 1) : extractSignalName(signal);
    if (info.signal_path.empty())
        info.signal_path = clock_detail::eventLogic(signal, *home);
    info.enable = sec.iffCondition;
    info.is_posedge = sec.edge == (inverted ? EdgeKind::NegEdge : EdgeKind::PosEdge);
    info.is_negedge = sec.edge == (inverted ? EdgeKind::PosEdge : EdgeKind::NegEdge);
    return info;
}

// Extract all signal events from a TimingControl (handles both single event and event list)
static std::vector<EventInfo> extractEvents(const slang::ast::TimingControl& timing, const slang::ast::Scope& scope) {
    std::vector<EventInfo> events;

    if (timing.kind == slang::ast::TimingControlKind::SignalEvent) {
        events.push_back(parseSignalEvent(timing.as<slang::ast::SignalEventControl>(), scope));
    }
    else if (timing.kind == slang::ast::TimingControlKind::EventList) {
        auto& list = timing.as<slang::ast::EventListControl>();
        for (auto* ev : list.events) {
            if (ev && ev->kind == slang::ast::TimingControlKind::SignalEvent) {
                events.push_back(parseSignalEvent(ev->as<slang::ast::SignalEventControl>(), scope));
            }
        }
    }
    return events;
}

// Classify events into clock and reset(s)
struct SensitivityInfo {
    std::string clock_name;
    std::string clock_path;
    Edge clock_edge = Edge::Posedge;
    std::string reset_name;
    std::string reset_path;
    bool reset_by_path = false; // EventInfo::by_path
    bool reset_is_async = false;
    ResetSignal::Polarity reset_polarity = ResetSignal::Polarity::ActiveLow;
};

static SensitivityInfo classifyEvents(const std::vector<EventInfo>& events, const slang::ast::Statement& body,
                                      bool* multi_clock_error = nullptr) {
    SensitivityInfo info;

    // Count clock-like signals in sensitivity list
    int clock_count = 0;
    for (auto& ev : events) {
        if (ClockTreeAnalyzer::isClockName(ev.signal_name) &&
            !ClockTreeAnalyzer::isResetName(ev.signal_name))
            clock_count++;
    }
    if (multi_clock_error)
        *multi_clock_error = (clock_count >= 2);

    // Heuristic: in always_ff @(posedge clk or negedge rst_n),
    // the clock is the posedge signal with a clock-like name,
    // the reset is the other signal.
    for (auto& ev : events) {
        bool looks_like_clock = ClockTreeAnalyzer::isClockName(ev.signal_name);
        bool looks_like_reset = ClockTreeAnalyzer::isResetName(ev.signal_name);

        if (looks_like_clock && !looks_like_reset) {
            if (info.clock_name.empty()) {
                info.clock_name = ev.signal_name;
                info.clock_path = ev.signal_path;
                info.clock_edge = ev.is_posedge ? Edge::Posedge : Edge::Negedge;
            }
        }
        else if (looks_like_reset && !looks_like_clock) {
            info.reset_name = ev.signal_name;
            info.reset_path = ev.signal_path;
            info.reset_by_path = ev.by_path;
            info.reset_is_async = true; // in sensitivity list = async reset
            info.reset_polarity = ev.is_negedge ?
                ResetSignal::Polarity::ActiveLow : ResetSignal::Polarity::ActiveHigh;
        }
    }

    // Fallback: if no clock found by name, use the first event that is no reset, a posedge if there is one.
    // An `if` that tests a reset without a reset name loads constants, and none tests the clock.
    if (info.clock_name.empty() && !events.empty()) {
        std::vector<std::string> tested;
        auto isConstant = [](const slang::ast::Statement* branch) {
            std::vector<AssignInfo> writes;
            if (branch)
                collectAssignments(*branch, writes);
            return branch && std::ranges::all_of(writes, [](const auto& write) { return write.rhs_signals.empty(); });
        };
        body.visit(slang::ast::makeVisitor([&](auto& self, const slang::ast::ConditionalStatement& branch) {
            if (isConstant(&branch.ifTrue) || isConstant(branch.ifFalse))
                for (const auto& condition : branch.conditions)
                    std::ranges::move(clock_detail::expressionDependencies(*condition.expr),
                                      std::back_inserter(tested));
            self.visitDefault(branch);
        }));
        const auto& clock = *std::ranges::min_element(events, {}, [&](const EventInfo& ev) {
            const auto reads = clock_detail::expressionDependencies(*ev.signal);
            const bool reset =
                ClockTreeAnalyzer::isResetName(ev.signal_name) || std::ranges::all_of(reads, [&](const auto& path) {
                    return std::ranges::find(tested, path) != tested.end();
                });
            return 2 * reset + !ev.is_posedge;
        });
        info.clock_name = clock.signal_name;
        info.clock_path = clock.signal_path;
        info.clock_edge = clock.is_posedge ? Edge::Posedge : Edge::Negedge;
    }

    return info;
}

// Bit intervals [first, second) of one variable, sorted, disjoint and merged.
using BitIntervals = std::vector<std::pair<int64_t, int64_t>>;

// Upper bound of a write to the whole variable, whatever its width.
constexpr int64_t kAllBits = std::numeric_limits<int64_t>::max();

static BitIntervals uniteBits(BitIntervals bits, const BitIntervals& more) {
    bits.insert(bits.end(), more.begin(), more.end());
    std::sort(bits.begin(), bits.end());
    BitIntervals merged;
    for (const auto& interval : bits) {
        if (!merged.empty() && interval.first <= merged.back().second)
            merged.back().second = std::max(merged.back().second, interval.second);
        else
            merged.push_back(interval);
    }
    return merged;
}

// The bits of `bits` outside `removed` (both sorted and disjoint).
static BitIntervals subtractBits(const BitIntervals& bits, const BitIntervals& removed) {
    BitIntervals left;
    for (auto [low, high] : bits) {
        for (const auto& cut : removed) {
            if (cut.second <= low || cut.first >= high)
                continue;
            if (cut.first > low)
                left.emplace_back(low, cut.first);
            low = std::max(low, cut.second);
            if (low >= high)
                break;
        }
        if (low < high)
            left.emplace_back(low, high);
    }
    return left;
}

// The bits a write to `target` sets, when it writes the whole variable (any
// width) or a constant part of it; empty for a dynamic index. `eval` holds
// the variables of the loops around the write.
static BitIntervals targetBits(const slang::ast::Expression& target, slang::ast::EvalContext& eval) {
    if (namedSignal(target) || target.kind == slang::ast::ExpressionKind::MemberAccess)
        return {{0, kAllBits}};
    if (const auto span = constantBitSpan(target, &eval))
        return {{span->lsb, span->lsb + span->width}};
    return {};
}

// What controls a write: the signals its if/case conditions read, by name
// (FFNode::capture_conditions), these conditions, and the terms the
// conditions whose true branch holds it imply (FFNode::load_gates).
struct WriteControls {
    std::vector<std::string> guards;
    std::vector<const slang::ast::Expression*> conditions;
    std::vector<LoadGate> gates;
};

// Per-variable assignment info for FF classification (LHS variable + RHS fanin)
struct FFAssignInfo {
    FFNode::SelectedCopy selected_copy;
    const slang::ast::Expression* target = nullptr;
    std::string lhs_name;
    std::vector<std::string> rhs_signals;
    const slang::ast::Expression* value = nullptr;
    std::vector<std::string> guard_signals;
    std::vector<const slang::ast::Expression*> conditions; // WriteControls::conditions, plus a hold select
    std::vector<LoadGate> gates;                           // WriteControls::gates, plus a hold select's terms
    bool hold = false;                                     // `q <= q`: not a load
    std::string declared_path;
};

static const slang::ast::Expression& withoutConversions(const slang::ast::Expression& expr) {
    const slang::ast::Expression* e = &expr;
    while (e->kind == slang::ast::ExpressionKind::Conversion)
        e = &e->as<slang::ast::ConversionExpression>().operand();
    return *e;
}

// Declared paths of the run-time signals `expr` reads, except for those that `skip` takes.
static void collectReadPaths(const slang::ast::Expression& expr, std::vector<std::string>& paths,
                             const std::function<bool(const slang::ast::ValueSymbol&)>& skip) {
    auto add = [&](const slang::ast::ValueExpressionBase& named, const std::string& select) {
        if (const auto* inside = modportValue(named))
            return collectReadPaths(*inside, paths, skip);
        const auto kind = named.symbol.kind;
        if (kind == slang::ast::SymbolKind::Parameter || kind == slang::ast::SymbolKind::TypeParameter ||
            kind == slang::ast::SymbolKind::EnumValue || skip(named.symbol))
            return;
        paths.push_back(canonicalSignal(named.symbol).getHierarchicalPath() + select);
    };
    expr.visit(slang::ast::makeVisitor(
        [&](auto& visitor, const slang::ast::ElementSelectExpression& select) {
            const auto* named = select.value().as_if<slang::ast::ValueExpressionBase>();
            if (const auto index = named ? selectedIndices(select, *named) : std::nullopt)
                add(*named, "[" + std::to_string(index->left) + "]");
            else
                visitor.visitDefault(select);
        },
        [&](auto& visitor, const slang::ast::CallExpression& call) {
            for (const auto& read : subroutineReads(call)) {
                const FixedIndices fixed(read.fixed);
                collectReadPaths(*read.expr, paths, skip);
            }
            for (const auto* input : inoutReads(call))
                input->visit(visitor);
            visitor.visitDefault(call);
        },
        [&](auto& visitor, const slang::ast::AssignmentExpression& assign) {
            if (!assign.isLValueArg())
                return visitor.visitDefault(assign);
            for (const auto* index : indicesOf(assign.left())) // of an output argument
                index->visit(visitor);
        },
        [&](auto&, const slang::ast::ValueExpressionBase& named) { add(named, ""); }));
}

// The counters and temporaries of an always block. In a condition one stands for what it is computed from: it is no
// flop, and one that a block without a name declares has the path of a signal of that name outside.
class BlockVariables {
public:
    BlockVariables(const slang::ast::Statement& body, const BlockTemporaries& temps) {
        using namespace slang::ast;
        std::vector<AssignInfo> writes;
        collectAssignments(body, writes, true);
        std::unordered_set<const ValueSymbol*> counters;
        std::unordered_set<const Expression*> outputs;
        for (const auto& write : writes) {
            auto& sources = sources_[writtenVariable(*write.target)];
            for (const auto* read : readBy(write).expressions)
                sources.insert(read);
            sources.insert(write.guards.begin(), write.guards.end());
            outputs.insert(write.assignment);
            for (const auto* counter : loopCounters(write))
                counters.insert(counter);
        }
        // `ok = $cast(t, a)` writes `t` as well.
        body.visit(makeVisitor(
            [&](auto& visitor, const CallExpression& call) {
                for (const auto* argument : call.arguments())
                    if (const auto* output = argument ? argument->template as_if<AssignmentExpression>() : nullptr;
                        output && call.isSystemCall() && !outputs.contains(output))
                        lost_.insert(writtenVariable(output->left()));
                visitor.visitDefault(call);
            },
            [&](auto& visitor, const VariableDeclStatement& declaration) { visitInitializer(declaration, visitor); },
            [&](auto& visitor, const ForeachLoopStatement& loop) {
                for (const auto* counter : loopCounters(loop)) {
                    counters.insert(counter);
                    sources_[counter]; // it depends on nothing
                }
                visitor.visitDefault(loop);
            }));
        for (const auto& write : writtenByCalls(body, true))
            lost_.insert(write.symbol);
        auto isOther = [&](const ValueSymbol* symbol) {
            const auto* variable = symbol ? symbol->as_if<VariableSymbol>() : nullptr;
            return !variable || !(variable->lifetime == VariableLifetime::Automatic || counters.contains(variable) ||
                                  std::ranges::find(temps.known, variable) != temps.known.end());
        };
        std::erase_if(lost_, isOther);
        std::erase_if(sources_, [&](const auto& entry) { return isOther(entry.first) || lost_.contains(entry.first); });
    }

    // FFNode::load_condition_reads and load_condition_bits.
    void addReads(const std::vector<const slang::ast::Expression*>& conditions, std::vector<std::string>& paths,
                  std::vector<BitsRead>& bits) {
        Reads reads;
        std::unordered_set<const slang::ast::ValueSymbol*> own;
        add(conditions, reads, own);
        for (const auto* variable : own) {
            const auto [known, added] = reads_.try_emplace(variable);
            if (added) {
                std::unordered_set<const slang::ast::ValueSymbol*> all{variable};
                std::vector<const slang::ast::ValueSymbol*> open{variable};
                while (!open.empty()) {
                    std::unordered_set<const slang::ast::ValueSymbol*> next;
                    add(sources_.at(open.back()), known->second, next);
                    open.pop_back();
                    std::ranges::copy_if(next, std::back_inserter(open),
                                         [&](const auto* source) { return all.insert(source).second; });
                }
                known->second.sort();
            }
            std::ranges::copy(known->second.paths, std::back_inserter(reads.paths));
            std::ranges::copy(known->second.bits, std::back_inserter(reads.bits));
        }
        reads.sort();
        paths = std::move(reads.paths);
        bits = std::move(reads.bits);
    }

private:
    struct Reads {
        std::vector<std::string> paths;
        std::vector<BitsRead> bits;
        void sort() {
            auto keepOne = [](auto& reads) {
                std::ranges::sort(reads);
                const auto repeated = std::ranges::unique(reads);
                reads.erase(repeated.begin(), repeated.end());
            };
            keepOne(paths);
            keepOne(bits);
        }
    };

    // Adds the reads of `expressions`, and to `own` the variables of the block among them.
    void add(const std::ranges::range auto& expressions, Reads& reads,
             std::unordered_set<const slang::ast::ValueSymbol*>& own) const {
        for (const auto* expression : expressions) {
            collectReadPaths(*expression, reads.paths, [&](const slang::ast::ValueSymbol& symbol) {
                const auto* signal = &canonicalSignal(symbol);
                if (lost_.contains(signal)) { // no signal has this name
                    reads.paths.push_back(signal->getHierarchicalPath() + " (variable)");
                    return true;
                }
                const auto variable = sources_.find(signal);
                if (variable != sources_.end())
                    own.insert(variable->first);
                return variable != sources_.end();
            });
            std::ranges::copy(bitsRead(*expression), std::back_inserter(reads.bits));
        }
    }

    std::unordered_map<const slang::ast::ValueSymbol*, std::unordered_set<const slang::ast::Expression*>> sources_;
    std::unordered_set<const slang::ast::ValueSymbol*> lost_;         // written in a way that is not known
    std::unordered_map<const slang::ast::ValueSymbol*, Reads> reads_; // with those of all that it is computed from
};

// The terms a true condition implies (LoadGate): the condition itself when
// it is a signal or a bit of one, each side of `&&` / `&`, and `a != b` /
// `a ^ b` of two such signals.
static void collectLoadGates(const slang::ast::Expression& cond, std::vector<LoadGate>& gates) {
    using EK = slang::ast::ExpressionKind;
    const auto& e = withoutConversions(cond);
    if (const auto& returned = throughGetters(e); &returned != &e)
        return collectLoadGates(returned, gates);
    // An automatic variable is no flop, but can have the path of one (BlockVariables).
    auto signalPath = [](const slang::ast::Expression& expr) {
        const auto* symbol = writtenVariable(expr);
        const auto* variable = symbol ? symbol->as_if<slang::ast::VariableSymbol>() : nullptr;
        return variable && variable->lifetime == slang::ast::VariableLifetime::Automatic ? std::string{}
                                                                                         : eventSignalPath(expr);
    };
    if (e.kind == EK::NamedValue || e.kind == EK::HierarchicalValue || e.kind == EK::MemberAccess ||
        e.kind == EK::ElementSelect) {
        if (auto path = signalPath(e); !path.empty())
            gates.push_back({std::move(path), {}});
        return;
    }
    if (e.kind != EK::BinaryOp)
        return;
    using BO = slang::ast::BinaryOperator;
    const auto& binary = e.as<slang::ast::BinaryExpression>();
    if (binary.op == BO::LogicalAnd || binary.op == BO::BinaryAnd) {
        collectLoadGates(binary.left(), gates);
        collectLoadGates(binary.right(), gates);
    } else if (binary.op == BO::Inequality || binary.op == BO::CaseInequality || binary.op == BO::BinaryXor) {
        auto left = signalPath(withoutConversions(binary.left()));
        auto right = signalPath(withoutConversions(binary.right()));
        if (!left.empty() && !right.empty())
            gates.push_back({std::move(left), std::move(right)});
    }
}

static bool hasSequentialEdgeEvent(const std::vector<EventInfo>& events) {
    return std::any_of(events.begin(), events.end(), [](const EventInfo& ev) {
        return ev.is_posedge || ev.is_negedge;
    });
}

static std::optional<bool> constantBit(const slang::ast::Expression& expr);

static FFNode::SelectedCopy selectedCopy(const slang::ast::ConditionalExpression& mux) {
    using namespace slang::ast;
    if (mux.conditions.size() != 1 || mux.conditions.front().pattern)
        return {};
    const auto* data = constantBit(mux.right()) ? &mux.left() : constantBit(mux.left()) ? &mux.right() : nullptr;
    if (!data)
        return {};
    const auto& bit = data->unwrapImplicitConversions();
    if (bit.type->getBitWidth() != 1 || !namedSignal(bit))
        return {};
    const auto* guard = &mux.conditions.front().expr->unwrapImplicitConversions();
    if (const auto* compare = guard->as_if<BinaryExpression>();
        compare && (compare->op == BinaryOperator::Equality || compare->op == BinaryOperator::CaseEquality)) {
        const auto& key = compare->right().unwrapImplicitConversions();
        if (const auto* value = key.getConstant()) {
            if (!value->isInteger() || value->integer().hasUnknown())
                return {};
        } else if (const auto* literal = key.as_if<IntegerLiteral>(); !literal || literal->getValue().hasUnknown())
            return {};
        guard = &compare->left().unwrapImplicitConversions();
    }
    const auto* selector = namedSignal(*guard);
    return selector ? FFNode::SelectedCopy{namedSignal(bit), selector} : FFNode::SelectedCopy{};
}

// Collect the assignments that an expression makes
static void collectAssignedVars(const slang::ast::Expression& expr, std::vector<FFAssignInfo>& assign_infos,
                                const WriteControls& controls) {
    for (const auto* made : assignmentsIn(expr)) {
        // LHS shape handling (NamedValue / paired Concatenation
        // / fallback broadcast) is shared with collectAssignments
        // in ast_utils.cpp -- both consumers need positional
        // bit-aware matching for the ZipCPU 2-FF concat idiom.
        const auto& assignment = *made;
        const auto& lhs = assignment.left();
        const bool directMember = (lhs.kind == slang::ast::ExpressionKind::MemberAccess ||
                                   lhs.kind == slang::ast::ExpressionKind::HierarchicalValue) &&
                                  lhs.type && lhs.type->isFixedSize();
        const std::string memberPath = directMember ? eventSignalPath(lhs) : std::string{};
        // `q <= q` holds; `q <= c ? a : q` loads `a` only when `c` holds, and `a` can hold in the same way.
        const auto* target = namedSignal(withoutConversions(lhs));
        auto isTarget = [target](const slang::ast::Expression& expr) {
            return target && namedSignal(withoutConversions(expr)) == target;
        };
        const auto* value = &withoutConversions(assignment.right());
        const bool hold = isTarget(*value);
        auto conditions = controls.conditions;
        auto gates = controls.gates;
        while (const auto* select = value->as_if<slang::ast::ConditionalExpression>()) {
            const bool gate = isTarget(select->right());
            if (select->conditions.size() != 1 || select->conditions[0].pattern || !(gate || isTarget(select->left())))
                break;
            const auto& condition = *select->conditions[0].expr;
            conditions.push_back(&condition);
            if (gate)
                collectLoadGates(condition, gates);
            value = &withoutConversions(gate ? select->left() : select->right());
        }
        splitAssignmentTargets(assignment, [&](std::string lhs_name, std::vector<std::string> rhs_signals,
                                               const slang::ast::Expression& leaf, const slang::ast::Expression* rhs) {
            FFAssignInfo info;
            info.target = &leaf;
            info.lhs_name = std::move(lhs_name);
            info.rhs_signals = std::move(rhs_signals);
            info.value = rhs ? rhs : &assignment.right();
            info.guard_signals = controls.guards;
            info.conditions = conditions;
            if (rhs && controls.guards.empty() && !assignment.isCompound() && leaf.type->isIntegral() &&
                leaf.type->getBitWidth() == 1) {
                if (const auto* mux = rhs->unwrapImplicitConversions().as_if<slang::ast::ConditionalExpression>()) {
                    info.selected_copy = selectedCopy(*mux);
                    if (info.selected_copy.selector) {
                        const auto& select = *mux->conditions.front().expr;
                        collectReferencedSignals(select, info.guard_signals);
                        info.conditions.push_back(&select);
                    }
                }
            }
            info.gates = gates;
            info.hold = hold;
            info.declared_path = memberPath;
            assign_infos.push_back(std::move(info));
        });
    }
}

// Collect the assignments of a statement (the FF registers) with fanin info
static void collectAssignedVars(const slang::ast::Statement& stmt, std::vector<FFAssignInfo>& assign_infos,
                                const WriteControls& controls) {
    switch (stmt.kind) {
        case slang::ast::StatementKind::ExpressionStatement: {
            auto& exprStmt = stmt.as<slang::ast::ExpressionStatement>();
            auto& expr = exprStmt.expr;
            if (const auto* body = taskRegisterWrites(expr))
                return collectAssignedVars(*body, assign_infos, controls);
            collectAssignedVars(expr, assign_infos, controls);
            if (expr.kind == slang::ast::ExpressionKind::Call) {
                splitCallOutputs(expr.as<slang::ast::CallExpression>(),
                                 [&](const slang::ast::AssignmentExpression&, std::string lhs_name,
                                     std::vector<std::string> rhs_signals, const slang::ast::Expression& target,
                                     const slang::ast::Expression& value,
                                     std::span<const slang::ast::Expression* const> guards) {
                                     FFAssignInfo info;
                                     info.target = &target;
                                     info.lhs_name = std::move(lhs_name);
                                     info.rhs_signals = std::move(rhs_signals);
                                     info.value = &value;
                                     info.guard_signals = controls.guards;
                                     info.conditions = controls.conditions;
                                     info.gates = controls.gates;
                                     // The task body's own conditions on this output.
                                     for (const auto* guard : guards) {
                                         collectReferencedSignals(*guard, info.guard_signals);
                                         info.conditions.push_back(guard);
                                     }
                                     assign_infos.push_back(std::move(info));
                                 });
            }
            break;
        }
        case slang::ast::StatementKind::Timed: {
            auto& timed = stmt.as<slang::ast::TimedStatement>();
            collectAssignedVars(timed.stmt, assign_infos, controls);
            break;
        }
        case slang::ast::StatementKind::Block: {
            auto& block = stmt.as<slang::ast::BlockStatement>();
            collectAssignedVars(block.body, assign_infos, controls);
            break;
        }
        case slang::ast::StatementKind::List: {
            auto& list = stmt.as<slang::ast::StatementList>();
            for (auto* child : list.list)
                if (child)
                    collectAssignedVars(*child, assign_infos, controls);
            break;
        }
        case slang::ast::StatementKind::Conditional: {
            auto& cond = stmt.as<slang::ast::ConditionalStatement>();
            if (const auto known = constantBranch(cond)) {
                if (const auto* taken = *known ? &cond.ifTrue : cond.ifFalse)
                    collectAssignedVars(*taken, assign_infos, controls);
                break;
            }
            auto branch = controls;
            for (const auto& condition : cond.conditions) {
                collectAssignedVars(*condition.expr, assign_infos, controls);
                collectReferencedSignals(*condition.expr, branch.guards);
                branch.conditions.push_back(condition.expr);
            }
            auto taken = branch;
            if (cond.conditions.size() == 1 && !cond.conditions[0].pattern)
                collectLoadGates(*cond.conditions[0].expr, taken.gates);
            collectAssignedVars(cond.ifTrue, assign_infos, taken);
            if (cond.ifFalse)
                collectAssignedVars(*cond.ifFalse, assign_infos, branch);
            break;
        }
        case slang::ast::StatementKind::Case: {
            const auto& caseStmt = stmt.as<slang::ast::CaseStatement>();
            if (const auto taken = constantArm(caseStmt)) {
                if (*taken)
                    collectAssignedVars(**taken, assign_infos, controls);
                break;
            }
            collectAssignedVars(caseStmt.expr, assign_infos, controls);
            auto items = controls;
            collectReferencedSignals(caseStmt.expr, items.guards);
            items.conditions.push_back(&caseStmt.expr);
            for (const auto& item : caseStmt.items)
                for (const auto* expr : item.expressions)
                    if (expr) {
                        // Only the first one is always evaluated.
                        collectAssignedVars(*expr, assign_infos,
                                            expr == caseStmt.items[0].expressions[0] ? controls : items);
                        collectReferencedSignals(*expr, items.guards);
                        items.conditions.push_back(expr);
                    }
            for (const auto& item : caseStmt.items)
                collectAssignedVars(*item.stmt, assign_infos, items);
            if (caseStmt.defaultCase)
                collectAssignedVars(*caseStmt.defaultCase, assign_infos, items);
            break;
        }
        default:
            if (const auto* body = loopBody(stmt))
                collectAssignedVars(*body, assign_infos, controls);
            break;
    }
}

// One name for each signal that these writes read. A second signal of one name, as in `if (s) q <= a.get(); else
// q <= b.get();` with two instances of an interface, has its path instead.
static std::vector<std::string> inputNames(const std::vector<const FFAssignInfo*>& writes,
                                           const slang::ast::ValueSymbol* written) {
    std::vector<NameRead> inputs; // the bits of a name that is read in several ways are not known
    auto add = [&](NameRead input) {
        const auto known = std::ranges::find(inputs, input.name, &NameRead::name);
        if (known == inputs.end())
            inputs.push_back(std::move(input));
        else if (known->signal != input.signal || known->bits != input.bits)
            known->bits.reset();
    };
    std::unordered_map<std::string, const slang::ast::ValueSymbol*> first;
    for (const auto* write : writes) {
        if (write->rhs_signals.empty())
            continue;
        const auto reads = write->value ? namesRead(*write->value) : std::vector<NameRead>{};
        for (const auto& name : write->rhs_signals) {
            bool known = false;
            for (auto read : reads) {
                if (read.name != name)
                    continue;
                known = true;
                const auto* signal = read.signal;
                if (read.own && (first.emplace(name, signal).first->second != signal ||
                                 (written && signal != written && signal->name == written->name))) {
                    read.name = signal->getHierarchicalPath() + name.substr(signal->name.size());
                    read.own = false;
                }
                add(std::move(read));
            }
            if (!known)
                add({name, nullptr, std::nullopt, false});
        }
    }
    // `a.req` is also the `req` of `a.get()`. Another field can have such a name, but not the same bits.
    auto same = [](const NameRead& a, const NameRead& b) {
        return a.signal && a.signal == b.signal && a.bits && a.bits == b.bits && !(a.own && b.own) &&
               (a.name.ends_with("." + b.name) || b.name.ends_with("." + a.name));
    };
    std::vector<std::string> names;
    for (auto input = inputs.begin(); input != inputs.end(); ++input)
        if (std::none_of(inputs.begin(), input, [&](const auto& earlier) { return same(earlier, *input); }))
            names.push_back(input->name);
    return names;
}

// The asynchronous reset of an always block, from its sensitivity list.
struct AsyncReset {
    std::string path;            // eventSignalPath of the reset event
    bool asserted_level = false; // its value while asserted: 0 for negedge
};

// A 0 or 1 constant, through conversions.
static std::optional<bool> constantBit(const slang::ast::Expression& expr) {
    if (const auto* value = expr.getConstant(); value && value->isInteger()) {
        const auto bit = value->integer().as<uint64_t>();
        return bit && *bit <= 1 ? std::optional<bool>(*bit == 1) : std::nullopt;
    }
    if (expr.kind == slang::ast::ExpressionKind::Conversion)
        return constantBit(expr.as<slang::ast::ConversionExpression>().operand());
    return std::nullopt;
}

// The value of `cond` while `reset` is asserted, when `cond` tests that
// reset alone (`!rst_n`, `~rst_n`, `rst`, `rst_n == 1'b0`, ...).
static std::optional<bool> valueWhileReset(const slang::ast::Expression& cond, const AsyncReset& reset) {
    using EK = slang::ast::ExpressionKind;
    switch (cond.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
    case EK::MemberAccess:
        if (cond.type && cond.type->getBitWidth() == 1 && eventSignalPath(cond) == reset.path)
            return reset.asserted_level;
        return std::nullopt;
    case EK::Conversion: {
        // Zero extension keeps a 1-bit value; sign extension does not.
        const auto& operand = cond.as<slang::ast::ConversionExpression>().operand();
        if (!operand.type || operand.type->isSigned())
            return std::nullopt;
        return valueWhileReset(operand, reset);
    }
    case EK::UnaryOp: {
        const auto& unary = cond.as<slang::ast::UnaryExpression>();
        const bool inverts =
            unary.op == slang::ast::UnaryOperator::LogicalNot ||
            (unary.op == slang::ast::UnaryOperator::BitwiseNot && cond.type && cond.type->getBitWidth() == 1);
        const auto value = inverts ? valueWhileReset(unary.operand(), reset) : std::nullopt;
        return value ? std::optional<bool>(!*value) : std::nullopt;
    }
    case EK::BinaryOp: {
        using BO = slang::ast::BinaryOperator;
        const auto& binary = cond.as<slang::ast::BinaryExpression>();
        const bool equal = binary.op == BO::Equality || binary.op == BO::CaseEquality;
        if (!equal && binary.op != BO::Inequality && binary.op != BO::CaseInequality)
            return std::nullopt;
        auto value = valueWhileReset(binary.left(), reset);
        auto constant = constantBit(binary.right());
        if (!value || !constant) {
            value = valueWhileReset(binary.right(), reset);
            constant = constantBit(binary.left());
        }
        if (!value || !constant)
            return std::nullopt;
        return (*value == *constant) == equal;
    }
    case EK::Call:
        if (const auto& value = throughGetters(cond); &value != &cond)
            return valueWhileReset(value, reset);
        return std::nullopt;
    default:
        return std::nullopt;
    }
}

// What the last write on one pass through an always block set each bit of
// one flop to. A bit in none of the sets is not written on that pass: it
// holds its value.
struct PassBits {
    BitIntervals copied;    // the same bits of one other signal, unchanged (copiesUnchanged)
    BitIntervals constant;  // a constant
    BitIntervals computed;  // anything else, including the flop's own value
    BitIntervals uncertain; // maybe written: a write through a dynamic index may have set them
    bool operator==(const PassBits&) const = default;
};

// One decision a pass took (an if condition's value, or a case item, the
// default or no item): the 1-bit signal level it amounts to, sampled at the
// clock edge, or nullopt when svlens cannot state it.
using PassCondition = std::optional<SignalLevel>;

struct CapturePass {
    std::vector<PassCondition> conditions;
    PassBits bits;
    bool operator==(const CapturePass&) const = default;
};

static void writeBits(PassBits& state, const BitIntervals& written, BitIntervals PassBits::* kind) {
    for (auto member : {&PassBits::copied, &PassBits::constant, &PassBits::computed, &PassBits::uncertain})
        state.*member = subtractBits(state.*member, written);
    state.*kind = uniteBits(std::move(state.*kind), written);
}

// A write through a dynamic index: any bit may change. A bit written before
// stays written, with a value svlens no longer knows; any other bit is now
// maybe written.
static void writeAnyBit(PassBits& state) {
    auto written = uniteBits(uniteBits(state.copied, state.constant), state.computed);
    state.copied.clear();
    state.constant.clear();
    state.uncertain = subtractBits({{0, kAllBits}}, written);
    state.computed = std::move(written);
}

// The one 1-bit signal `cond` tests, as valueWhileReset accepts it.
static std::string testedSignal(const slang::ast::Expression& cond) {
    using EK = slang::ast::ExpressionKind;
    switch (cond.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
    case EK::MemberAccess:
        return cond.type && cond.type->getBitWidth() == 1 ? eventSignalPath(cond) : std::string{};
    case EK::Conversion:
        return testedSignal(cond.as<slang::ast::ConversionExpression>().operand());
    case EK::UnaryOp:
        return testedSignal(cond.as<slang::ast::UnaryExpression>().operand());
    case EK::BinaryOp: {
        const auto& binary = cond.as<slang::ast::BinaryExpression>();
        if (constantBit(binary.right()))
            return testedSignal(binary.left());
        if (constantBit(binary.left()))
            return testedSignal(binary.right());
        return {};
    }
    default:
        return {};
    }
}

// The level of the one 1-bit signal `cond` tests at which `cond` is true,
// when it tests that signal alone (`srst`, `!srst`, `~srst_n`,
// `srst == 1'b0`, ...).
static std::optional<SignalLevel> levelWhenTrue(const slang::ast::Expression& cond) {
    auto path = testedSignal(cond);
    if (path.empty())
        return std::nullopt;
    const auto whenHigh = valueWhileReset(cond, AsyncReset{path, true});
    if (!whenHigh)
        return std::nullopt;
    return SignalLevel{std::move(path), *whenHigh};
}

// Root signals (hierarchical paths) a statement writes with a blocking
// assignment or an increment. A condition on such a signal can differ from
// the value sampled at the clock edge.
class BlockingWriteRoots : public slang::ast::ASTVisitor<BlockingWriteRoots, true, true> {
public:
    std::vector<std::string> roots;

    void handle(const slang::ast::ExpressionStatement& stmt) {
        // Ref arguments and module writes have no output assignment at
        // the call site. Inspect the same bound writes as the FF walk.
        if (const auto* body = taskRegisterWrites(stmt.expr))
            return body->visit(*this);
        visitDefault(stmt);
    }
    void handle(const slang::ast::AssignmentExpression& assign) {
        if (!assign.isNonBlocking())
            addRoot(assign.left());
        visitDefault(assign);
    }
    void handle(const slang::ast::SimpleAssignmentPatternExpression& pattern) {
        if (!pattern.isLValue) // else the assignment around it says how its elements are written
            visitDefault(pattern);
    }
    void handle(const slang::ast::UnaryExpression& unary) {
        using UO = slang::ast::UnaryOperator;
        if (unary.op == UO::Preincrement || unary.op == UO::Predecrement || unary.op == UO::Postincrement ||
            unary.op == UO::Postdecrement)
            addRoot(unary.operand());
        visitDefault(unary);
    }

private:
    void addRoot(const slang::ast::Expression& lhs) {
        using EK = slang::ast::ExpressionKind;
        switch (lhs.kind) {
        case EK::NamedValue:
        case EK::HierarchicalValue:
            roots.push_back(namedSignal(lhs)->getHierarchicalPath());
            break;
        case EK::ElementSelect:
            addRoot(lhs.as<slang::ast::ElementSelectExpression>().value());
            break;
        case EK::RangeSelect:
            addRoot(lhs.as<slang::ast::RangeSelectExpression>().value());
            break;
        case EK::MemberAccess:
            addRoot(lhs.as<slang::ast::MemberAccessExpression>().value());
            break;
        case EK::Conversion:
            addRoot(lhs.as<slang::ast::ConversionExpression>().operand());
            break;
        default:
            for (const auto* part : targetList(lhs).parts)
                if (part)
                    addRoot(*part);
            break;
        }
    }
};

static std::vector<std::string> blockingWriteRoots(const slang::ast::Statement& stmt) {
    BlockingWriteRoots finder;
    stmt.visit(finder);
    return std::move(finder.roots);
}

// The variables a statement may write, by name: assignment targets,
// incremented variables and anything passed to a subroutine with output,
// inout or ref arguments (a call such as $display only reads its
// arguments), and whether it may change any variable: it can leave early
// (return, disable, or a break or continue not inside one of its own
// loops) or calls a user task or function, whose body is not walked.
// Computed once per statement of an always block and shared by every flop's
// walk, so a flop's walk skips what cannot change it.
class StatementWrites {
public:
    bool mayChange(const slang::ast::Statement& stmt, std::string_view root) {
        const auto& facts = factsOf(stmt);
        return facts.any || facts.written.contains(root);
    }

    // The statements of a statement list, or the item statements of a case
    // statement, that may change `root`, in order. Indexed once per list or
    // case statement, so in a block that writes many flops a flop's walk
    // visits only the statements that may write it.
    std::vector<const slang::ast::Statement*> changing(const slang::ast::Statement& owner, std::string_view root) {
        const auto& index = indexOf(owner);
        static const std::vector<size_t> kNone;
        const auto own = index.by_root.find(root);
        const auto& positions = own != index.by_root.end() ? own->second : kNone;
        std::vector<size_t> merged;
        std::merge(positions.begin(), positions.end(), index.any.begin(), index.any.end(), std::back_inserter(merged));
        std::vector<const slang::ast::Statement*> statements;
        statements.reserve(merged.size());
        for (const auto position : merged)
            statements.push_back(index.children[position]);
        return statements;
    }

private:
    struct Facts {
        std::unordered_set<std::string_view> written;
        bool any = false;
    };
    struct Index {
        std::vector<const slang::ast::Statement*> children;
        std::unordered_map<std::string_view, std::vector<size_t>> by_root; // root -> positions writing it
        std::vector<size_t> any;                                           // positions that may change anything
    };

    const Facts& factsOf(const slang::ast::Statement& stmt) {
        auto [entry, added] = cache_.try_emplace(&stmt);
        if (added) {
            Collector collector;
            stmt.visit(collector);
            entry->second = {std::move(collector.written), collector.any};
        }
        return entry->second;
    }

    const Index& indexOf(const slang::ast::Statement& owner) {
        auto [entry, added] = index_.try_emplace(&owner);
        auto& index = entry->second;
        if (!added)
            return index;
        if (owner.kind == slang::ast::StatementKind::List) {
            for (const auto* child : owner.as<slang::ast::StatementList>().list)
                if (child)
                    index.children.push_back(child);
        } else if (owner.kind == slang::ast::StatementKind::Case) {
            for (const auto& item : owner.as<slang::ast::CaseStatement>().items)
                if (item.stmt)
                    index.children.push_back(item.stmt);
        }
        for (size_t position = 0; position < index.children.size(); ++position) {
            // factsOf may rehash cache_, but its references stay valid.
            const auto& facts = factsOf(*index.children[position]);
            if (facts.any) {
                index.any.push_back(position);
                continue;
            }
            for (const auto written : facts.written)
                index.by_root[written].push_back(position);
        }
        return index;
    }
    class Collector : public slang::ast::ASTVisitor<Collector, true, true> {
    public:
        std::unordered_set<std::string_view> written;
        bool any = false;

        template <typename T>
            requires std::is_same_v<T, slang::ast::ForLoopStatement> ||
                     std::is_same_v<T, slang::ast::ForeachLoopStatement> ||
                     std::is_same_v<T, slang::ast::WhileLoopStatement> ||
                     std::is_same_v<T, slang::ast::DoWhileLoopStatement> ||
                     std::is_same_v<T, slang::ast::RepeatLoopStatement> ||
                     std::is_same_v<T, slang::ast::ForeverLoopStatement>
        void handle(const T& loop) {
            ++loops_;
            visitDefault(loop);
            --loops_;
        }
        void handle(const slang::ast::ExpressionStatement& stmt) {
            if (const auto* body = taskRegisterWrites(stmt.expr))
                return body->visit(*this);
            visitDefault(stmt);
        }
        void handle(const slang::ast::BreakStatement&) { any |= loops_ == 0; }
        void handle(const slang::ast::ContinueStatement&) { any |= loops_ == 0; }

        void handle(const slang::ast::AssignmentExpression& assign) {
            ++writing_;
            assign.left().visit(*this);
            --writing_;
            assign.right().visit(*this);
        }
        void handle(const slang::ast::UnaryExpression& unary) {
            using UO = slang::ast::UnaryOperator;
            const bool steps = unary.op == UO::Preincrement || unary.op == UO::Predecrement ||
                               unary.op == UO::Postincrement || unary.op == UO::Postdecrement;
            writing_ += steps;
            visitDefault(unary);
            writing_ -= steps;
        }
        void handle(const slang::ast::CallExpression& call) {
            any |= !call.isSystemCall();
            const bool outputs = call.hasOutputArgs();
            writing_ += outputs;
            visitDefault(call);
            writing_ -= outputs;
        }
        void handle(const slang::ast::ValueExpressionBase& named) {
            if (writing_)
                written.insert(namedSignal(named)->name);
        }
        void handle(const slang::ast::ReturnStatement&) { any = true; }
        void handle(const slang::ast::DisableStatement&) { any = true; }

    private:
        int writing_ = 0;
        int loops_ = 0;
    };
    std::unordered_map<const slang::ast::Statement*, Facts> cache_;
    std::unordered_map<const slang::ast::Statement*, Index> index_;
};

// A statement the pass walk does not model changes a flop only when it
// names it, leaves the block early (return, disable) or calls a user task
// or function.
class OpaqueEffect : public slang::ast::ASTVisitor<OpaqueEffect, true, true> {
public:
    explicit OpaqueEffect(std::string_view root) : root_(root) {}
    bool found = false;

    void handle(const slang::ast::ValueExpressionBase& named) { found |= namedSignal(named)->name == root_; }
    void handle(const slang::ast::CallExpression& call) {
        found |= !call.isSystemCall();
        visitDefault(call);
    }
    void handle(const slang::ast::ReturnStatement&) { found = true; }
    void handle(const slang::ast::DisableStatement&) { found = true; }

private:
    std::string_view root_;
};

// Every pass through an always block body, for one flop: the decisions it
// took and what its last writes set each bit to. While the asynchronous
// reset is asserted the block runs only its reset branch, so a test of that
// reset follows only the other branch. Conditions and case selectors that
// constants and loop variables decide take their one branch; for loops
// whose variables start, stop and step on constants, and foreach loops over
// fixed ranges, run every iteration. Gives up (nullopt) on anything else
// that may change the flop: a loop it cannot count, a break, continue,
// return or disable, a user task or function called as a statement, an
// unknown statement naming the flop, or too many passes. `unstated` holds
// the root signals whose level a condition cannot be stated by (see
// stateable()).
class CaptureWalk {
public:
    // `loaded` gets the bits of the variable, as writtenBits() counts them, that the flop loads on some pass,
    // with `constants` also those that it only sets to a constant.
    CaptureWalk(const std::string& var, const slang::ast::Expression& target, bool whole, const AsyncReset* reset,
                const std::vector<std::string>& unstated, StatementWrites& writes, const slang::ast::Symbol& block,
                BitIntervals* loaded = nullptr, bool constants = false)
        : var_(var), root_(var_.substr(0, var_.find_first_of(".["))), member_(root_ != var_), whole_(whole),
          reset_(reset), unstated_(unstated), writes_(writes), eval_(block), loaded_(loaded), constants_(constants) {
        if (const auto* signal = targetSignal(target)) {
            root_ = signal->name; // can have a dot or bracket
            member_ = var_ != (namedByPath(target) ? signal->getHierarchicalPath() : root_);
        }
        eval_.pushEmptyFrame();
    }

    std::optional<std::vector<CapturePass>> run(const slang::ast::Statement& stmt) {
        std::vector<CapturePass> passes(1);
        if (!walk(stmt, passes))
            return std::nullopt;
        return passes;
    }

private:
    static constexpr size_t kMaxPasses = 64;
    static constexpr uint64_t kMaxLoopIterations = 1024;
    static constexpr size_t kMaxSteps = 100000;

    bool walk(const slang::ast::Statement& stmt, std::vector<CapturePass>& passes) {
        using SK = slang::ast::StatementKind;
        if (++steps_ > kMaxSteps)
            return false;
        if (!writes_.mayChange(stmt, root_))
            return true;
        switch (stmt.kind) {
        case SK::Empty:
            return true;
        case SK::ExpressionStatement: {
            const auto& expr = stmt.as<slang::ast::ExpressionStatement>().expr;
            if (const auto* body = taskRegisterWrites(expr)) {
                const bool outer = std::exchange(expanded_, true);
                const bool followed = walk(*body, passes);
                expanded_ = outer;
                return followed;
            }
            // bitsWrittenAs() leaves the writes of such a call to writtenByCalls().
            if (constants_ && expr.kind == slang::ast::ExpressionKind::Call)
                return true;
            const auto writes = assignmentsIn(expr);
            if (writes.size() != 1 || expr.kind != slang::ast::ExpressionKind::Assignment)
                return opaque(stmt);
            assign(*writes.front(), passes);
            return true;
        }
        case SK::Timed:
            return walk(stmt.as<slang::ast::TimedStatement>().stmt, passes);
        case SK::Block: {
            const auto& block = stmt.as<slang::ast::BlockStatement>();
            if (block.blockKind != slang::ast::StatementBlockKind::Sequential)
                return opaque(stmt);
            return walk(block.body, passes);
        }
        case SK::List:
            for (const auto* child : writes_.changing(stmt, root_))
                if (!walk(*child, passes))
                    return false;
            return true;
        case SK::Conditional:
            return conditional(stmt.as<slang::ast::ConditionalStatement>(), passes);
        case SK::Case:
            return caseStatement(stmt.as<slang::ast::CaseStatement>(), passes);
        case SK::ForLoop:
            return forLoop(stmt.as<slang::ast::ForLoopStatement>(), passes);
        case SK::ForeachLoop:
            return foreachLoop(stmt.as<slang::ast::ForeachLoopStatement>(), passes);
        case SK::Break:
        case SK::Continue:
        case SK::Return:
        case SK::Disable:
            return constants_; // bitsWrittenAs() may have the bits that such a statement skips
        default:
            return opaque(stmt);
        }
    }

    bool opaque(const slang::ast::Statement& stmt) const {
        OpaqueEffect effect(root_);
        stmt.visit(effect);
        return !effect.found;
    }

    void assign(const slang::ast::AssignmentExpression& assignment, std::vector<CapturePass>& passes) {
        splitAssignmentTargets(assignment, [&](std::string lhs_name, std::vector<std::string> rhs_signals,
                                               const slang::ast::Expression& target,
                                               const slang::ast::Expression* rhs) {
            if (lhs_name != var_) {
                if (lhs_name.size() > var_.size() && lhs_name.starts_with(var_) && lhs_name[var_.size()] == '.')
                    assignMember(target, rhs ? *rhs : assignment.right(), assignment.isCompound(), passes);
                return;
            }
            if (loaded_ && (constants_ || !rhs_signals.empty())) {
                std::vector<FixedIndex> fixed;
                for (const auto* index : indicesOf(target))
                    if (const auto value = index->eval(eval_); value.isInteger())
                        fixed.emplace_back(index, value.integer().as<int32_t>().value_or(-1));
                const FixedIndices scope(fixed);
                const auto row = writtenBits(target);
                if (row && constants_ && expanded_ && !assignment.isNonBlocking())
                    addChanged(target, rhs ? *rhs : assignment.right(), row->first);
                else if (row)
                    *loaded_ = uniteBits(std::move(*loaded_), {*row});
                else if (constants_)
                    *loaded_ = {{0, kAllBits}};
            }
            const auto bits = whole_ ? BitIntervals{{0, kAllBits}} : targetBits(target, eval_);
            if (bits.empty()) {
                for (auto& pass : passes)
                    writeAnyBit(pass.bits);
                return;
            }
            // A copy of the flop's own bits holds them: an enable, not a copy.
            BitIntervals PassBits::* kind = &PassBits::computed;
            const bool readsItself = std::find(rhs_signals.begin(), rhs_signals.end(), var_) != rhs_signals.end();
            if (!assignment.isCompound() && !readsItself) {
                if (rhs && (whole_ ? isPlainCopy(*rhs, &eval_) : copiesUnchanged(target, *rhs, &eval_)))
                    kind = &PassBits::copied;
                else if ((rhs ? *rhs : assignment.right()).eval(eval_))
                    kind = &PassBits::constant;
            }
            for (auto& pass : passes)
                writeBits(pass.bits, bits, kind);
        });
    }

    // An expanded routine that writes a part of the flop gives the other bits their own value again.
    void addChanged(const slang::ast::Expression& target, const slang::ast::Expression& value, int64_t lo) {
        auto widthOf = [](const slang::ast::Expression& expr) { return int64_t(expr.type->getSelectableWidth()); };
        const std::pair bits{lo, lo + widthOf(value)};
        const auto* from = &value;
        // A narrower type in between, such as that of an argument, cuts bits off, and a real one rounds.
        while (const auto* conversion = from->as_if<slang::ast::ConversionExpression>()) {
            if (!conversion->isImplicit() || !conversion->operand().type->isIntegral() ||
                widthOf(conversion->operand()) < widthOf(value))
                break;
            from = &conversion->operand();
        }
        const bool same = widthOf(*from) == widthOf(value) && from->kind != slang::ast::ExpressionKind::Conversion;
        if (const auto* choice = from->as_if<slang::ast::ConditionalExpression>(); same && choice) {
            addChanged(target, choice->left(), lo);
            addChanged(target, choice->right(), lo);
        } else if (const auto* parts = from->as_if<slang::ast::ConcatenationExpression>(); same && parts) {
            int64_t end = bits.second;
            for (const auto* part : parts->operands()) {
                end -= widthOf(*part);
                addChanged(target, *part, end);
            }
        } else if (!same || targetSignal(*from) != targetSignal(target) || writtenBits(*from) != bits ||
                   !constantBitSpan(*from, &eval_)) // an index that moves has all bits that it can pick
            *loaded_ = uniteBits(std::move(*loaded_), {bits});
    }

    // A write to a member of the flop (`s3.a <= 1'b0` after `s3 <= s2`)
    // overrides the member's bits, as a bit select does: a constant ties
    // them off, and any other value is not the stage's copy (it is the
    // member's own fanin, not the flop's). A member svlens cannot place in
    // the flop's bits (an unpacked struct, a dynamic index, a member of a
    // member flop) may have changed any bit.
    void assignMember(const slang::ast::Expression& target, const slang::ast::Expression& value, bool compound,
                      std::vector<CapturePass>& passes) {
        const auto bits = member_ ? BitIntervals{} : memberBits(target);
        if (bits.empty()) {
            for (auto& pass : passes)
                writeAnyBit(pass.bits);
            return;
        }
        const auto kind = !compound && value.eval(eval_) ? &PassBits::constant : &PassBits::computed;
        for (auto& pass : passes)
            writeBits(pass.bits, bits, kind);
    }

    // The bits of the flop that `target` (a packed struct member of it, or a
    // constant select of one) names; empty when svlens cannot place them.
    BitIntervals memberBits(const slang::ast::Expression& target) {
        using EK = slang::ast::ExpressionKind;
        switch (target.kind) {
        case EK::NamedValue:
        case EK::HierarchicalValue:
            if (!target.type || !target.type->isIntegral())
                return {};
            return {{0, static_cast<int64_t>(target.type->getBitWidth())}};
        case EK::MemberAccess: {
            const auto& access = target.as<slang::ast::MemberAccessExpression>();
            const auto outer = memberBits(access.value());
            if (outer.size() != 1 || access.member.kind != slang::ast::SymbolKind::Field || !access.value().type ||
                !access.value().type->isIntegral() || !target.type || !target.type->isIntegral())
                return {};
            const auto low =
                outer[0].first + static_cast<int64_t>(access.member.as<slang::ast::FieldSymbol>().bitOffset);
            return {{low, low + static_cast<int64_t>(target.type->getBitWidth())}};
        }
        case EK::ElementSelect:
        case EK::RangeSelect: {
            // constantBitSpan places the select in the member it selects from.
            const slang::ast::Expression* member = &target;
            while (member->kind == EK::ElementSelect || member->kind == EK::RangeSelect)
                member = member->kind == EK::ElementSelect ? &member->as<slang::ast::ElementSelectExpression>().value()
                                                           : &member->as<slang::ast::RangeSelectExpression>().value();
            const auto outer = memberBits(*member);
            const auto span = constantBitSpan(target, &eval_);
            if (outer.size() != 1 || !span)
                return {};
            return {{outer[0].first + span->lsb, outer[0].first + span->lsb + span->width}};
        }
        default:
            return {};
        }
    }

    // Adds a decision to a pass; false when it contradicts one the pass
    // already took on the same stated signal level.
    static bool decide(std::vector<PassCondition>& conditions, PassCondition decision) {
        if (decision) {
            for (const auto& taken : conditions) {
                if (taken && taken->path == decision->path)
                    return taken->high == decision->high;
            }
        }
        conditions.push_back(std::move(decision));
        return true;
    }

    // The passes that leave `pass` through its branches. When every branch
    // leaves the flop the same, the decision does not matter for it and the
    // pass stays one.
    bool join(const CapturePass& pass, std::vector<std::vector<CapturePass>>& branches,
              std::vector<CapturePass>& out) const {
        const PassBits* first = nullptr;
        bool same = true;
        for (const auto& branch : branches)
            for (const auto& taken : branch) {
                if (!first)
                    first = &taken.bits;
                else
                    same &= taken.bits == *first;
            }
        if (!first)
            return true;
        if (same) {
            out.push_back(CapturePass{pass.conditions, *first});
            return true;
        }
        // Passes that took the same decisions and leave the flop the same
        // are one pass.
        for (auto& branch : branches)
            for (auto& taken : branch) {
                if (std::find(out.begin(), out.end(), taken) != out.end())
                    continue;
                out.push_back(std::move(taken));
                if (out.size() > kMaxPasses)
                    return false;
            }
        return true;
    }

    // `stmt` run from `pass` after `decision`; empty when the decision
    // contradicts the pass.
    bool branch(const CapturePass& pass, PassCondition decision, const slang::ast::Statement* stmt,
                std::vector<std::vector<CapturePass>>& branches) {
        CapturePass start = pass;
        if (!decide(start.conditions, std::move(decision))) {
            branches.emplace_back();
            return true;
        }
        branches.push_back({std::move(start)});
        return !stmt || walk(*stmt, branches.back());
    }

    // The level a condition amounts to when it is `value`, from the level at
    // which it is true. None for a signal in `unstated_`: one this block
    // writes with a blocking assignment (the condition may not read the value
    // sampled at the edge) or another event of its sensitivity list (an
    // asynchronous control acts between edges, so no sampled level selects
    // what the flop holds).
    std::optional<SignalLevel> stateable(const std::optional<SignalLevel>& whenTrue, bool value) const {
        if (!whenTrue)
            return std::nullopt;
        for (const auto& root : unstated_) {
            const auto& path = whenTrue->path;
            if (path == root || (path.size() > root.size() && path.starts_with(root) &&
                                 (path[root.size()] == '.' || path[root.size()] == '[')))
                return std::nullopt;
        }
        return SignalLevel{whenTrue->path, whenTrue->high == value};
    }

    bool conditional(const slang::ast::ConditionalStatement& cond, std::vector<CapturePass>& passes) {
        if (cond.conditions.size() != 1 || cond.conditions[0].pattern)
            return opaque(cond);
        const auto& test = *cond.conditions[0].expr;
        if (reset_) {
            if (const auto inReset = valueWhileReset(test, *reset_)) {
                const slang::ast::Statement* running = *inReset ? cond.ifFalse : &cond.ifTrue;
                return !running || walk(*running, passes);
            }
        }
        if (const auto known = test.eval(eval_)) {
            const slang::ast::Statement* taken = known.isTrue() ? &cond.ifTrue : cond.ifFalse;
            return !taken || walk(*taken, passes);
        }
        const auto whenTrue = levelWhenTrue(test);
        std::vector<CapturePass> out;
        for (const auto& pass : passes) {
            std::vector<std::vector<CapturePass>> branches;
            if (!branch(pass, stateable(whenTrue, true), &cond.ifTrue, branches) ||
                !branch(pass, stateable(whenTrue, false), cond.ifFalse, branches) || !join(pass, branches, out))
                return false;
        }
        passes = std::move(out);
        return true;
    }

    // Whether one item of a case always matches: a promise, or one for each value of a narrow selector.
    bool isFull(const slang::ast::CaseStatement& stmt) {
        using Check = slang::ast::UniquePriorityCheck;
        using Condition = slang::ast::CaseStatementCondition;
        if (!stmt.defaultCase && (stmt.check == Check::Unique || stmt.check == Check::Priority))
            return true;
        const auto& selector = *stmt.expr.unwrapImplicitConversions().type;
        const auto& type = *stmt.expr.type;
        const auto bits = selector.getBitWidth();
        if (!selector.isIntegral() || !type.isIntegral() || bits > 8 || stmt.condition == Condition::Inside)
            return false;
        std::vector<slang::ConstantValue> values;
        for (const auto& item : stmt.items)
            for (const auto* expr : item.expressions)
                if (auto value = expr->eval(eval_); value.isInteger())
                    values.push_back(std::move(value));
        auto matches = [&](const slang::SVInt& number, const slang::SVInt& item) {
            return stmt.condition == Condition::Normal          ? exactlyEqual(number, item)
                   : stmt.condition == Condition::WildcardJustZ ? caseZWildcardEqual(number, item)
                                                                : caseXWildcardEqual(number, item);
        };
        for (uint64_t n = 0; n >> bits == 0; ++n) {
            const auto number = slang::SVInt(bits, n, type.isSigned()).resize(type.getBitWidth());
            if (std::ranges::none_of(values, [&](const auto& value) { return matches(number, value.integer()); }))
                return false;
        }
        return true;
    }

    // A case statement: each item that may change the flop, then the
    // default or, without one, the pass on which no item matches and nothing
    // is written. The items that cannot change the flop leave it as it is:
    // one pass for all of them.
    bool caseStatement(const slang::ast::CaseStatement& stmt, std::vector<CapturePass>& passes) {
        if (const auto [taken, known] = stmt.getKnownBranch(eval_); known)
            return !taken || walk(*taken, passes);
        const auto changing = writes_.changing(stmt, root_);
        const bool defaultChanges = stmt.defaultCase && writes_.mayChange(*stmt.defaultCase, root_);
        const bool holds = changing.size() < stmt.items.size() || !(defaultChanges || isFull(stmt));
        std::vector<CapturePass> out;
        for (const auto& pass : passes) {
            std::vector<std::vector<CapturePass>> branches;
            for (const auto* item : changing)
                if (!branch(pass, std::nullopt, item, branches))
                    return false;
            if (defaultChanges && !branch(pass, std::nullopt, stmt.defaultCase, branches))
                return false;
            if ((holds && !branch(pass, std::nullopt, nullptr, branches)) || !join(pass, branches, out))
                return false;
        }
        passes = std::move(out);
        return true;
    }

    // A body that changes its own loop variables runs iterations the loop
    // header does not predict.
    bool writesLoopVariable(const slang::ast::Statement& body,
                            const std::vector<const slang::ast::ValueSymbol*>& vars) {
        // An outer loop gets here on each of its passes.
        const auto [found, added] = moved_counters_.try_emplace(&body);
        if (added) {
            const auto roots = blockingWriteRoots(body);
            const auto called = writtenByCalls(body, false);
            found->second = std::any_of(vars.begin(), vars.end(), [&](const slang::ast::ValueSymbol* var) {
                return std::find(roots.begin(), roots.end(), var->getHierarchicalPath()) != roots.end() ||
                       std::ranges::find(called, var, &CallWrite::symbol) != called.end();
            });
        }
        return found->second;
    }

    // The loops below run `body` once per iteration with the loop variables
    // bound in `eval_`, and give up (opaque) when they cannot count the
    // iterations.
    bool forLoop(const slang::ast::ForLoopStatement& loop, std::vector<CapturePass>& passes) {
        std::vector<const slang::ast::ValueSymbol*> vars;
        auto release = [&](bool result) {
            for (const auto* var : vars)
                eval_.deleteLocal(var);
            return result;
        };
        for (const auto* var : loop.loopVars) {
            const auto* init = var->getInitializer();
            auto value = init ? init->eval(eval_) : slang::ConstantValue();
            if (!value)
                return release(opaque(loop));
            eval_.createLocal(var, std::move(value));
            vars.push_back(var);
        }
        for (const auto* init : loop.initializers) {
            if (init->kind != slang::ast::ExpressionKind::Assignment)
                return release(opaque(loop));
            const auto& assignment = init->as<slang::ast::AssignmentExpression>();
            if (assignment.isCompound() || assignment.left().kind != slang::ast::ExpressionKind::NamedValue)
                return release(opaque(loop));
            auto value = assignment.right().eval(eval_);
            if (!value)
                return release(opaque(loop));
            const auto& symbol = assignment.left().as<slang::ast::NamedValueExpression>().symbol;
            eval_.createLocal(&symbol, std::move(value));
            vars.push_back(&symbol);
        }
        if (vars.empty() || !loop.stopExpr || writesLoopVariable(loop.body, vars))
            return release(opaque(loop));
        for (uint64_t iteration = 0;; ++iteration) {
            const auto more = loop.stopExpr->eval(eval_);
            if (!more)
                return release(opaque(loop));
            if (!more.isTrue())
                break;
            if (iteration == kMaxLoopIterations)
                return release(opaque(loop));
            if (!walk(loop.body, passes))
                return release(false);
            for (const auto* step : loop.steps)
                if (!step->eval(eval_))
                    return release(opaque(loop));
        }
        return release(true);
    }

    bool foreachLoop(const slang::ast::ForeachLoopStatement& loop, std::vector<CapturePass>& passes) {
        std::vector<std::pair<const slang::ast::ValueSymbol*, slang::ConstantRange>> dims;
        uint64_t iterations = 1;
        for (const auto& dim : loop.loopDims) {
            if (!dim.loopVar)
                continue;
            if (!dim.range)
                return opaque(loop);
            dims.emplace_back(dim.loopVar, *dim.range);
            iterations *= dim.range->fullWidth();
            if (iterations > kMaxLoopIterations)
                return opaque(loop);
        }
        std::vector<const slang::ast::ValueSymbol*> vars;
        for (const auto& dim : dims)
            vars.push_back(dim.first);
        if (dims.empty() || writesLoopVariable(loop.body, vars))
            return opaque(loop);
        for (const auto* var : vars)
            eval_.createLocal(var);
        // Each dimension from its left bound to its right, outer first.
        std::function<bool(size_t)> iterate = [&](size_t depth) {
            if (depth == dims.size())
                return walk(loop.body, passes);
            const auto [var, range] = dims[depth];
            const int64_t step = range.left <= range.right ? 1 : -1;
            for (int64_t index = range.left;; index += step) {
                *eval_.findLocal(var) = slang::ConstantValue(slang::SVInt(32, static_cast<uint64_t>(index), true));
                if (!iterate(depth + 1))
                    return false;
                if (index == range.right)
                    return true;
            }
        };
        const bool walked = iterate(0);
        for (const auto* var : vars)
            eval_.deleteLocal(var);
        return walked;
    }

    const std::string& var_;
    std::string root_; // the name of its variable
    bool member_;      // whether it is a member of that variable
    bool whole_;       // whether each write by its name sets all of it
    const AsyncReset* reset_;
    const std::vector<std::string>& unstated_;
    StatementWrites& writes_;
    slang::ast::EvalContext eval_;
    BitIntervals* loaded_;
    bool expanded_ = false; // in the body of a routine
    bool constants_;
    size_t steps_ = 0;
    std::unordered_map<const slang::ast::Statement*, bool> moved_counters_; // writesLoopVariable() of a loop body
};

std::optional<BitIntervals> bitsWrittenAs(const std::string& name, const slang::ast::Expression& target,
                                          const slang::ast::Statement& body, const slang::ast::Symbol& block) {
    BitIntervals bits;
    StatementWrites writes;
    const std::vector<std::string> unstated;
    if (!CaptureWalk(name, target, true, nullptr, unstated, writes, block, &bits, true).run(body))
        return std::nullopt;
    return bits;
}

// How one flop is written, from every pass through its always block.
struct CaptureShape {
    bool every_clock = false;                              // every bit written on every pass
    bool plain = false;                                    // FFNode::plain_capture
    std::vector<std::vector<SignalLevel>> copy_conditions; // FFNode::copy_conditions; empty unless plain
};

static CaptureShape captureShape(const slang::ast::Statement& body, const std::string& var,
                                 const slang::ast::Expression& target, int64_t width, bool whole,
                                 const AsyncReset* reset, const slang::ast::Symbol& block,
                                 const std::vector<std::string>& unstated, StatementWrites& writes) {
    CaptureShape shape;
    const auto passes = CaptureWalk(var, target, whole, reset, unstated, writes, block).run(body);
    if (!passes)
        return shape;
    shape.every_clock = shape.plain = true;
    // A flop of `width` bits can lie anywhere in the variable that the block writes a part of.
    BitIntervals all;
    int64_t written = 0;
    for (const auto& pass : *passes)
        all = uniteBits(uniteBits(uniteBits(std::move(all), pass.bits.copied), pass.bits.constant), pass.bits.computed);
    for (const auto& [low, high] : all)
        written += high - low;
    if (written != width)
        all = {{0, width}};
    BitIntervals everCopied;
    bool everyEdge = false;
    for (const auto& pass : *passes) {
        const auto values = uniteBits(pass.bits.copied, pass.bits.constant);
        shape.every_clock &= subtractBits(all, uniteBits(values, pass.bits.computed)).empty();
        shape.plain &= subtractBits(all, values).empty();
        everCopied = uniteBits(std::move(everCopied), pass.bits.copied);
        if (!subtractBits(all, pass.bits.copied).empty())
            continue;
        // A pass that copies every bit: the levels that select it, when
        // every decision on the way can be stated.
        std::vector<SignalLevel> levels;
        const bool stated = std::all_of(pass.conditions.begin(), pass.conditions.end(), [&](const PassCondition& c) {
            if (c)
                levels.push_back(*c);
            return c.has_value();
        });
        if (!stated)
            continue;
        everyEdge |= levels.empty();
        shape.copy_conditions.push_back(std::move(levels));
    }
    shape.plain &= subtractBits(all, everCopied).empty();
    if (!shape.plain)
        shape.copy_conditions.clear();
    else if (everyEdge)
        shape.copy_conditions = {{}};
    return shape;
}

namespace {

// Bit indices of one register read by a set of expressions. `whole` marks a
// read that is not one constant bit or a constant slice.
struct RegisterReads {
    std::set<int64_t> bits;
    bool whole = false;
};

// Reads of one self-shift register inside its module, split into the reads
// of its own writes (the shift) and every other read (its consumers). Port
// connections of child instances count; the children's bodies do not.
class ShiftRegisterReads : public slang::ast::ASTVisitor<ShiftRegisterReads, true, true> {
public:
    using Blocks = std::map<const slang::ast::ProceduralBlockSymbol*, std::set<int64_t>>;
    using Routines = std::unordered_set<const slang::ast::SubroutineSymbol*>;
    /// Skips the statements of the `modelled` blocks. Other modules use the routines in `outside`.
    explicit ShiftRegisterReads(const slang::ast::ValueSymbol& reg, bool lanes = false,
                                const Blocks* modelled = nullptr, Routines outside = {})
        : reg_(reg), lanes_(lanes), modelled_(modelled), opaque_(std::move(outside)) {}

    RegisterReads own;
    RegisterReads other;
    // The element that each element takes, or none for a value from elsewhere.
    std::map<int64_t, std::optional<int64_t>> taken;
    bool shift_shaped = true; // every own write is a constant or gives each element one such value
    // A write acts at once, or sets other registers too. Then the syntax does not tell which stage a
    // register takes: `s = {s[0], d}; q <= s[1];` copies the first one.
    bool ordered = false;

    void handle(const slang::ast::ProceduralBlockSymbol& block) {
        using BK = slang::ast::ProceduralBlockKind;
        if (modelled_ && modelled_->contains(&block)) {
            if (const auto* timed = block.getBody().as_if<slang::ast::TimedStatement>()) {
                timed->visitExprs(*this);
                slang::ast::EvalContext eval(block);
                timed->stmt.visit(slang::ast::makeVisitor(
                    [](auto&, const slang::ast::ImmediateAssertionStatement&) {},
                    [](auto& self, const slang::ast::ConditionalStatement& stmt) {
                        for (const auto* arm : liveArms(stmt))
                            arm->visit(self);
                    },
                    [&](auto& self, const slang::ast::CaseStatement& stmt) {
                        const auto [taken, known] = stmt.getKnownBranch(eval);
                        if (!known)
                            self.visitDefault(stmt);
                        else if (taken)
                            taken->visit(self);
                    },
                    [&](auto&, const slang::ast::ExpressionStatement& stmt) {
                        // The model has no reads of a call that is not expanded. One that only prints takes no stage.
                        if (!expand(stmt) && stmt.expr.kind == slang::ast::ExpressionKind::Call &&
                            std::ranges::any_of(writtenByCalls(stmt, true), &keepsValue))
                            visitDefault(stmt);
                    }));
            }
            return;
        }
        const bool outer =
            std::exchange(runs_once_, block.procedureKind == BK::Initial || block.procedureKind == BK::Final);
        visitDefault(block);
        runs_once_ = outer;
    }
    // The body with the arguments of the call tells what a routine that shifts the register reads. For any
    // other one the declaration counts, too, because another module can call it: see finish().
    void handle(const slang::ast::ExpressionStatement& stmt) {
        const auto* body = expand(stmt);
        if (body)
            body->visit(*this);
        const auto* call = stmt.expr.as_if<slang::ast::CallExpression>();
        // Something outside can read the arguments that a static routine keeps.
        if (!body || (call && !call->isSystemCall() && opaque_.contains(std::get<0>(call->subroutine))))
            visitDefault(stmt);
    }
    void handle(const slang::ast::CallExpression& call) {
        if (!call.isSystemCall())
            opaque_.insert(std::get<0>(call.subroutine));
        visitDefault(call);
    }
    void handle(const slang::ast::SubroutineSymbol& sub) { routines_.push_back(&sub); }
    void finish() {
        in_routine_ = true;
        // A body can call, and so make opaque, any other routine.
        while (std::erase_if(routines_, [&](const auto* sub) {
            if (expanded_.contains(sub) && !opaque_.contains(sub) && useOf(*sub).writes)
                return false;
            visitDefault(*sub);
            return true;
        })) {}
    }
    void handle(const slang::ast::AssignmentExpression& assign) {
        if (!writes(assign.left())) {
            visitDefault(assign);
            return;
        }
        ordered |= !runs_once_ && (!assign.isNonBlocking() || !writesOnly(assign.left()));
        const auto& rhs = assign.right().unwrapImplicitConversions();
        std::vector<std::string> signals;
        collectReferencedSignals(rhs, signals);
        shift_shaped &= signals.empty() || recordTaken(assign.left(), rhs);
        current_ = &own;
        rhs.visit(*this);
        current_ = &other;
    }
    void handle(const slang::ast::MemberAccessExpression& member) {
        if (isRegister(member.value()) && member.member.kind == slang::ast::SymbolKind::Field &&
            member.type->getBitWidth() == 1)
            current_->bits.insert(member.member.as<slang::ast::FieldSymbol>().bitOffset);
        else
            visitDefault(member);
    }
    void handle(const slang::ast::ElementSelectExpression& select) {
        if (!holdsStages(select.value())) {
            visitDefault(select);
            return;
        }
        const auto* index = select.selector().getConstant();
        const auto bit = index && *index && index->isInteger() ? index->integer().as<int64_t>() : std::nullopt;
        if (bit)
            current_->bits.insert(*bit);
        else
            current_->whole = true;
        select.selector().visit(*this);
        visitLane(select.value());
    }
    void handle(const slang::ast::RangeSelectExpression& select) {
        if (!holdsStages(select.value())) {
            visitDefault(select);
            return;
        }
        visitLane(select.value());
        const auto part = selectedIndices(select, select.value());
        if (!part) {
            current_->whole = true;
            return;
        }
        for (int64_t i = part->lower(); i <= part->upper(); ++i)
            current_->bits.insert(i);
    }
    // The loop only takes the bounds of the array that it names.
    void handle(const slang::ast::ForeachLoopStatement& loop) { loop.body.visit(*this); }
    void handle(const slang::ast::ConditionalExpression& choice) {
        if (const auto* side = choice.knownSide())
            side->visit(*this);
        else
            visitDefault(choice);
    }
    // An assertion is no hardware that takes a stage.
    void handle(const slang::ast::ImmediateAssertionStatement&) {}
    void handle(const slang::ast::ConcurrentAssertionStatement&) {}
    void handle(const slang::ast::ValueExpressionBase& named) { // also by a path, as in g_sync.q or bus.q
        if (const auto* value = modportValue(named))
            value->visit(*this);
        else if (isRegister(named))
            current_->whole = true;
    }
    void handle(const slang::ast::InstanceSymbol& inst) { inst.visitExprs(*this); }
    // A register that is itself a port is read outside this module, where
    // this scan cannot see which bits are used. A port expression names them.
    void handle(const slang::ast::PortSymbol& port) {
        if (const auto* parts = port.getInternalExpr())
            parts->visit(*this);
        else if (port.internalSymbol == &reg_)
            other.whole = true;
        visitDefault(port);
    }
    void handle(const slang::ast::MultiPortSymbol& port) {
        for (const auto* part : port.ports)
            part->visit(*this);
    }
    void handle(const slang::ast::GenerateBlockSymbol& block) {
        if (!block.isUninstantiated)
            visitDefault(block);
    }

    // Whether `test` holds for one of the names that `lhs` writes.
    static bool anyTarget(const slang::ast::Expression& lhs, const auto& test) {
        using EK = slang::ast::ExpressionKind;
        switch (lhs.kind) {
        case EK::NamedValue:
        case EK::HierarchicalValue:
            return test(lhs);
        case EK::ElementSelect:
            return anyTarget(lhs.as<slang::ast::ElementSelectExpression>().value(), test);
        case EK::RangeSelect:
            return anyTarget(lhs.as<slang::ast::RangeSelectExpression>().value(), test);
        case EK::MemberAccess:
            return anyTarget(lhs.as<slang::ast::MemberAccessExpression>().value(), test);
        case EK::Concatenation: {
            const auto operands = lhs.as<slang::ast::ConcatenationExpression>().operands();
            return std::any_of(operands.begin(), operands.end(), [&](const slang::ast::Expression* operand) {
                return operand && anyTarget(*operand, test);
            });
        }
        default:
            return false;
        }
    }

private:
    static bool keepsValue(const CallWrite& write) {
        using SK = slang::ast::SymbolKind;
        const auto scope = write.symbol->getParentScope()->asSymbol().kind;
        return scope != SK::Subroutine && scope != SK::StatementBlock;
    }
    // What a routine and those that it calls do with the register.
    struct Use {
        bool names = false;
        bool writes = false;
    };
    Use useIn(const auto& node) {
        using namespace slang::ast;
        Use use;
        node.visit(makeVisitor(
            [&](auto&, const ValueExpressionBase& value) { use.names |= isRegister(value) || modportValue(value); },
            [&](auto& visitor, const AssignmentExpression& assign) {
                use.writes |= writes(assign.left());
                visitor.visitDefault(assign);
            },
            [&](auto& visitor, const CallExpression& call) {
                if (!call.isSystemCall()) {
                    const auto inner = useOf(*std::get<0>(call.subroutine));
                    use.names |= inner.names;
                    use.writes |= inner.writes;
                }
                visitor.visitDefault(call);
            }));
        return use;
    }
    Use useOf(const slang::ast::SubroutineSymbol& sub) {
        if (const auto [it, added] = uses_.try_emplace(&sub); !added)
            return it->second;
        return uses_[&sub] = useIn(sub.getBody());
    }
    const slang::ast::Statement* expand(const slang::ast::ExpressionStatement& stmt) {
        // A body can be much larger than its declaration, so read only one that matters.
        const auto* body = !in_routine_ && useIn(stmt).names ? taskRegisterWrites(stmt.expr) : nullptr;
        if (body)
            markExpanded(stmt);
        return body;
    }
    void markExpanded(const auto& node) {
        node.visit(slang::ast::makeVisitor([&](auto& visitor, const slang::ast::CallExpression& call) {
            if (!call.isSystemCall())
                if (const auto* sub = std::get<0>(call.subroutine); expanded_.insert(sub).second)
                    markExpanded(sub->getBody());
            visitor.visitDefault(call);
        }));
    }
    bool isRegister(const slang::ast::Expression& expr) const { return namedSignal(expr) == &reg_; }
    // Whether the elements of `expr` are the stages: the register, or one of its lanes.
    bool holdsStages(const slang::ast::Expression& expr) const {
        const auto* lane = expr.as_if<slang::ast::ElementSelectExpression>();
        return lanes_ ? lane && isRegister(lane->value()) : isRegister(expr);
    }
    void visitLane(const slang::ast::Expression& stages) {
        if (const auto* lane = stages.as_if<slang::ast::ElementSelectExpression>())
            lane->selector().visit(*this);
    }
    // The elements that `expr` names, the least significant one first. None unless it is the register
    // or a constant part of it.
    std::vector<int64_t> elements(const slang::ast::Expression& expr) const {
        using namespace slang::ast;
        const auto& type = reg_.getType();
        if (!type.isIntegral() || !type.hasFixedRange())
            return {};
        std::optional<slang::ConstantRange> part;
        if (const auto* element = expr.as_if<ElementSelectExpression>(); element && isRegister(element->value())) {
            part = selectedIndices(expr, element->value());
        } else if (const auto* slice = expr.as_if<RangeSelectExpression>(); slice && isRegister(slice->value())) {
            part = selectedIndices(expr, slice->value());
        } else if (const auto* member = expr.as_if<MemberAccessExpression>();
                   member && isRegister(member->value()) && member->member.kind == SymbolKind::Field) {
            const auto low = static_cast<int32_t>(member->member.as<FieldSymbol>().bitOffset);
            part.emplace(low + static_cast<int32_t>(member->type->getBitWidth()) - 1, low);
        } else if (isRegister(expr)) {
            part = type.getFixedRange();
        }
        std::vector<int64_t> found;
        if (part)
            for (int64_t i = part->right; found.size() < part->width(); i += part->left < part->right ? -1 : 1)
                found.push_back(i);
        return found;
    }
    // False for logic, a run-time index, or an element that takes different values.
    bool recordTaken(const slang::ast::Expression& lhs, const slang::ast::Expression& rhs) {
        const auto written = elements(lhs);
        if (written.empty())
            return false;
        const size_t width = reg_.getType().getBitWidth() / reg_.getType().getFixedRange().width();
        std::vector<const slang::ast::Expression*> parts{&rhs};
        if (const auto* concat = rhs.as_if<slang::ast::ConcatenationExpression>())
            parts.assign(concat->operands().rbegin(), concat->operands().rend());
        size_t at = 0; // in bits
        for (const auto* part : parts) {
            if (!part || !isShiftOperand(*part))
                return false;
            const auto own = elements(withoutConversions(*part));
            const size_t end = at + part->type->getBitWidth();
            if (end > written.size() * width ||
                (own.empty() ? targetSignal(*part) == &reg_ : at % width || end - at != own.size() * width))
                return false;
            for (size_t i = at / width; i * width < end; ++i) {
                const auto from = own.empty() ? std::nullopt : std::optional(own[i - at / width]);
                if (const auto [it, added] = taken.try_emplace(written[i], from); !added && it->second != from)
                    return false;
            }
            at = end;
        }
        return at == written.size() * width;
    }
    bool writes(const slang::ast::Expression& lhs) const {
        return anyTarget(lhs, [&](const auto& name) { return isRegister(name); });
    }
    bool writesOnly(const slang::ast::Expression& lhs) const {
        const auto* parts = lhs.as_if<slang::ast::ConcatenationExpression>();
        return parts
                   ? std::ranges::all_of(parts->operands(), [&](const auto* part) { return part && writesOnly(*part); })
                   : writes(lhs);
    }
    // A plain copy, or a constant slice of a plain value (`q[N-2:0]`).
    static bool isShiftOperand(const slang::ast::Expression& expr) {
        if (isPlainCopy(expr))
            return true;
        if (expr.kind != slang::ast::ExpressionKind::RangeSelect)
            return false;
        const auto& select = expr.as<slang::ast::RangeSelectExpression>();
        return select.getSelectionKind() == slang::ast::RangeSelectionKind::Simple && select.left().getConstant() &&
               select.right().getConstant() && isPlainCopy(select.value());
    }

    const slang::ast::ValueSymbol& reg_;
    const bool lanes_; // each element of the register is a shift register
    const Blocks* modelled_;
    bool runs_once_ = false;
    bool in_routine_ = false;
    std::vector<const slang::ast::SubroutineSymbol*> routines_;
    Routines expanded_, opaque_;
    std::unordered_map<const slang::ast::SubroutineSymbol*, Use> uses_;
    RegisterReads* current_ = &other;
};

// How other instances than its own use a signal: by a path such as u_sync.q or bus.q.
class PathUses : public slang::ast::ASTVisitor<PathUses, true, true> {
public:
    struct Use {
        const slang::ast::InstanceBodySymbol* body;
        const slang::ast::Expression* read; // the largest select around the path, or null for one that is written
    };
    std::unordered_map<const slang::ast::ValueSymbol*, std::vector<Use>> found;
    ShiftRegisterReads::Routines routines; // that another module calls, or whose static local something else reads
    std::unordered_set<const slang::ast::ValueSymbol*> written; // by them, see follow()

    void follow(const slang::ast::SubroutineSymbol& sub) {
        if (!followed_.insert(&sub).second)
            return;
        sub.getBody().visit(slang::ast::makeVisitor(
            [&](auto& visitor, const slang::ast::AssignmentExpression& assign) {
                ShiftRegisterReads::anyTarget(assign.left(), [&](const auto& name) {
                    written.insert(namedSignal(name));
                    return false;
                });
                visitor.visitDefault(assign);
            },
            [&](auto& visitor, const slang::ast::CallExpression& call) {
                if (!call.isSystemCall())
                    follow(*std::get<0>(call.subroutine));
                visitor.visitDefault(call);
            }));
    }

    void handle(const slang::ast::CallExpression& call) {
        const auto* sub = call.isSystemCall() ? nullptr : std::get<0>(call.subroutine);
        if (const auto* scope = sub ? sub->getParentScope() : nullptr; scope && scope->getContainingInstance() != body_)
            routines.insert(sub);
        visitDefault(call);
    }
    void handle(const slang::ast::HierarchicalValueExpression& e) {
        if (const auto* owner = staticOwner(e.symbol))
            routines.insert(owner);
        const auto* outer = std::exchange(select_, select_ ? select_ : &e);
        add(e);
        select_ = outer;
    }
    void handle(const slang::ast::ElementSelectExpression& e) { visitSelect(e); }
    void handle(const slang::ast::RangeSelectExpression& e) { visitSelect(e); }
    void handle(const slang::ast::MemberAccessExpression& e) { visitSelect(e); }
    void handle(const slang::ast::AssignmentExpression& assign) {
        const bool outer = std::exchange(written_, true);
        assign.left().visit(*this);
        written_ = outer;
        assign.right().visit(*this);
    }
    void handle(const slang::ast::InstanceBodySymbol& body) {
        const auto* outer = std::exchange(body_, &body);
        visitDefault(body);
        body_ = outer;
    }

private:
    void add(const slang::ast::ValueExpressionBase& e) {
        if (const auto* inside = modportValue(e)) {
            inside->visit(
                slang::ast::makeVisitor([&](auto&, const slang::ast::ValueExpressionBase& part) { add(part); }));
            return;
        }
        const auto* symbol = namedSignal(e);
        if (const auto* scope = symbol->getParentScope(); !scope || scope->getContainingInstance() != body_)
            found[symbol].push_back({body_, written_ ? nullptr : select_});
    }
    void visitSelect(const auto& select) {
        const auto* outer = std::exchange(select_, select_ ? select_ : &select);
        visitDefault(select);
        select_ = outer;
    }

    ShiftRegisterReads::Routines followed_;
    const slang::ast::InstanceBodySymbol* body_ = nullptr;
    const slang::ast::Expression* select_ = nullptr;
    bool written_ = false;
};

// The variables that something reads outside the always blocks for which they are temporaries.
class OtherReads : public slang::ast::ASTVisitor<OtherReads, true, true> {
public:
    std::unordered_set<const slang::ast::ProceduralBlockSymbol*> callers;
    FFClassifier::BlockVariables temporaries;
    std::unordered_set<const slang::ast::ValueSymbol*> found;

    void handle(const slang::ast::ProceduralBlockSymbol& block) {
        block_ = &block;
        visitDefault(block);
        block_ = nullptr;
    }
    void handle(const slang::ast::SubroutineSymbol& sub) {
        using namespace slang::ast;
        // A module routine declaration is not a separate process. Examine
        // reads where each call runs. Keep other scopes conservative.
        const auto* inst = sub.getParentScope()->asSymbol().as_if<InstanceBodySymbol>();
        if (!inst || inst->getDefinition().definitionKind != DefinitionKind::Module)
            visitDefault(sub);
    }
    void handle(const slang::ast::ExpressionStatement& stmt) {
        if (block_ && callers.contains(block_))
            if (const auto* body = taskRegisterWrites(stmt.expr))
                return body->visit(*this);
        visitDefault(stmt);
    }
    void handle(const slang::ast::CallExpression& call) {
        // An opaque call might read prior state even inside the writer's
        // own block. Only a successfully expanded call can rule that out.
        for (const auto& read : subroutineReads(call))
            if (const auto* value = writtenVariable(*read.expr))
                found.insert(value);
        visitDefault(call);
    }
    void handle(const slang::ast::AssignmentExpression& assign) {
        if (assign.isCompound() || !assign.left().as_if<slang::ast::ValueExpressionBase>())
            assign.left().visit(*this);
        assign.right().visit(*this);
    }
    void handle(const slang::ast::ValueExpressionBase& e) {
        if (const auto* inside = modportValue(e)) {
            inside->visit(*this);
            return;
        }
        const auto* symbol = namedSignal(e);
        if (!temporaries.contains({block_, symbol}))
            found.insert(symbol);
    }
    void handle(const slang::ast::PortSymbol& port) {
        if (const auto* inside = port.internalSymbol ? port.internalSymbol->as_if<slang::ast::ValueSymbol>() : nullptr)
            found.insert(inside);
        else if (const auto* parts = port.getInternalExpr())
            parts->visit(*this);
    }
    void handle(const slang::ast::MultiPortSymbol& port) {
        for (const auto* part : port.ports)
            part->visit(*this);
    }
    void handle(const slang::ast::GenerateBlockSymbol& block) {
        if (!block.isUninstantiated)
            visitDefault(block);
    }

private:
    const slang::ast::ProceduralBlockSymbol* block_ = nullptr;
};

} // namespace

// Require an actual shift even for the two-stage fallback. XOR feedback
// has the same fanin names. Only count every stage for an unconditional
// shift with no consumers of the intermediate elements.
static void classifyShift(FFNode& ff, const slang::ast::VariableSymbol& reg, const slang::ast::Scope& scope,
                          bool everyClock, int packedStages) {
    const auto& type = reg.getType();
    if (!type.isIntegral() || !type.hasFixedRange())
        return;
    const slang::ast::Scope* body = &scope;
    while (body && body->asSymbol().kind != slang::ast::SymbolKind::InstanceBody)
        body = body->asSymbol().getParentScope();
    if (!body)
        return;
    ShiftRegisterReads reads(reg);
    body->asSymbol().as<slang::ast::InstanceBodySymbol>().visit(reads);
    reads.finish();
    if (reg.getParentScope()->getContainingInstance() != &body->asSymbol())
        reads.other.whole = true; // of an interface or another module, which can read it too: see proveShifts()
    if (packedStages) {
        // The joint assignment already transfers the oldest word to
        // the tail. Any other read can expose an intermediate stage.
        if (everyClock && !reads.other.whole && reads.other.bits.empty()) {
            ff.self_shift = true;
            ff.shift_stages = packedStages;
            ff.shift_step = static_cast<int>(type.getBitWidth()) / packedStages;
        }
        return;
    }
    const auto range = type.getFixedRange();
    if (range.width() < 2 || !reads.shift_shaped || reads.ordered || reads.taken.size() != range.width())
        return;
    // Each element takes the one beside it, all in one direction, and the first one a value from elsewhere.
    auto shifts = [&](int64_t step) {
        return std::ranges::all_of(reads.taken, [&](const auto& move) {
            const int64_t from = move.first - step;
            return move.second == (from < range.lower() || from > range.upper() ? std::nullopt : std::optional(from));
        });
    };
    const bool up = shifts(1);
    ff.self_shift = up || shifts(-1);
    if (ff.self_shift) {
        ff.shift_step = static_cast<int>(type.getBitWidth() / range.width()) * (up == range.isLittleEndian() ? 1 : -1);
        for (int bit = 0; std::abs(ff.shift_step) == 1 && bit < static_cast<int>(range.width()); ++bit)
            ff.shift_order.push_back(ff.shift_step > 0 ? bit : static_cast<int>(range.width()) - 1 - bit);
    }
    const int64_t tail = up ? range.upper() : range.lower();
    const bool tailOnly =
        std::all_of(reads.other.bits.begin(), reads.other.bits.end(), [&](int64_t element) { return element == tail; });
    if (ff.self_shift && everyClock && !reads.other.whole && tailOnly)
        ff.shift_stages = static_cast<int>(range.width());
}

// The writes of a block statement `body` whose asynchronous reset is
// `reset`: those in the branch that reset selects, and every other one.
struct ResetSplitWrites {
    const slang::ast::Statement* runningBody = nullptr;
    std::vector<AssignInfo> reset;
    std::vector<AssignInfo> running;
    // Per running write, the if/case branches around it (collectGuardedAssignments).
    std::vector<std::string> runningGuard;
    // The writes of each variable, in order, so a check costs its own writes.
    std::unordered_map<std::string, std::vector<const AssignInfo*>> resetOf;
    std::unordered_map<std::string, std::vector<const AssignInfo*>> runningOf;
};

static const std::vector<const AssignInfo*>&
writesOf(const std::unordered_map<std::string, std::vector<const AssignInfo*>>& writes, const std::string& var) {
    static const std::vector<const AssignInfo*> none;
    const auto it = writes.find(var);
    return it == writes.end() ? none : it->second;
}

// A guard condition as a structural key, so the same enable written
// in two always blocks (prim_fifo_async's counter and gray pointer
// are separate blocks under `if (fifo_incr_wptr)`) keys alike, while
// different conditions do not. Calls are excluded: two calls in one
// cycle need not return the same value. Nullopt for anything not
// serialized, which falls back to the statement's identity.
static std::optional<std::string> guardExprKey(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    auto join = [](const std::string& head, const std::vector<std::optional<std::string>>& parts) {
        std::string key = head + "(";
        for (const auto& part : parts) {
            if (!part)
                return std::optional<std::string>{};
            key += *part + ",";
        }
        return std::optional<std::string>{key + ")"};
    };
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
        return "v:" + namedSignal(expr)->getHierarchicalPath();
    case EK::IntegerLiteral:
    case EK::UnbasedUnsizedIntegerLiteral: {
        const auto* constant = expr.getConstant();
        if (!constant || !constant->isInteger() || constant->integer().hasUnknown())
            return std::nullopt;
        const auto bits = constant->integer().as<uint64_t>();
        if (!bits)
            return std::nullopt;
        const std::string type =
            expr.type ? std::to_string(expr.type->getBitWidth()) + (expr.type->isSigned() ? "s" : "u") : "?";
        return "c" + type + ":" + std::to_string(*bits);
    }
    case EK::UnaryOp: {
        const auto& unary = expr.as<slang::ast::UnaryExpression>();
        return join("u" + std::to_string(static_cast<int>(unary.op)), {guardExprKey(unary.operand())});
    }
    case EK::BinaryOp: {
        const auto& binary = expr.as<slang::ast::BinaryExpression>();
        auto typeTag = [](const slang::ast::Expression& e) {
            return e.type ? std::to_string(e.type->getBitWidth()) + (e.type->isSigned() ? "s" : "u") : std::string{"?"};
        };
        return join("b" + std::to_string(static_cast<int>(binary.op)) + "<" + typeTag(binary.left()) + "," +
                        typeTag(binary.right()) + ">",
                    {guardExprKey(binary.left()), guardExprKey(binary.right())});
    }
    case EK::ConditionalOp: {
        const auto& conditional = expr.as<slang::ast::ConditionalExpression>();
        if (conditional.conditions.size() != 1 || conditional.conditions[0].pattern)
            return std::nullopt;
        return join("?:", {guardExprKey(*conditional.conditions[0].expr), guardExprKey(conditional.left()),
                           guardExprKey(conditional.right())});
    }
    case EK::Concatenation: {
        std::vector<std::optional<std::string>> parts;
        for (const auto* operand : expr.as<slang::ast::ConcatenationExpression>().operands())
            parts.push_back(guardExprKey(*operand));
        return join("{}", parts);
    }
    case EK::Replication: {
        const auto& replication = expr.as<slang::ast::ReplicationExpression>();
        return join("rep", {guardExprKey(replication.count()), guardExprKey(replication.concat())});
    }
    case EK::ElementSelect: {
        const auto& select = expr.as<slang::ast::ElementSelectExpression>();
        return join("[]", {guardExprKey(select.value()), guardExprKey(select.selector())});
    }
    case EK::RangeSelect: {
        const auto& select = expr.as<slang::ast::RangeSelectExpression>();
        return join("[::" + std::to_string(static_cast<int>(select.getSelectionKind())),
                    {guardExprKey(select.value()), guardExprKey(select.left()), guardExprKey(select.right())});
    }
    case EK::MemberAccess: {
        const auto& member = expr.as<slang::ast::MemberAccessExpression>();
        return join("." + std::string(member.member.name), {guardExprKey(member.value())});
    }
    case EK::Conversion: {
        const auto& conversion = expr.as<slang::ast::ConversionExpression>();
        // Signedness is semantics, not decoration: signed'(mode) < 1
        // and unsigned'(mode) < 1 differ, so both the target and the
        // operand type belong in the key. Non-integral conversions
        // do not serialize.
        if (!expr.type || !expr.type->isIntegral() || !conversion.operand().type ||
            !conversion.operand().type->isIntegral())
            return std::nullopt;
        const std::string target = std::to_string(expr.type->getBitWidth()) + (expr.type->isSigned() ? "s" : "u");
        const std::string source = std::to_string(conversion.operand().type->getBitWidth()) +
                                   (conversion.operand().type->isSigned() ? "s" : "u");
        return join("cast<" + source + "->" + target + ">", {guardExprKey(conversion.operand())});
    }
    default:
        return std::nullopt;
    }
}

// collectAssignments, with each write's enclosing if/case branches below
// `stmt` as a key: equal keys mean the same branches, "" means none. A
// branch keys by its condition's structure (guardExprKey) when that
// serializes, so separate blocks under the same enable match; otherwise
// it keys by the statement's identity, which only matches itself.
static void collectGuardedAssignments(const slang::ast::Statement& stmt, const std::string& guard,
                                      std::vector<AssignInfo>& writes, std::vector<std::string>& guards) {
    using SK = slang::ast::StatementKind;
    auto branch = [&guard](const slang::ast::Statement& at, const std::string& arm) {
        return guard + std::to_string(reinterpret_cast<std::uintptr_t>(&at)) + arm + "/";
    };
    auto conditionBranch = [&guard, &branch](const slang::ast::Statement& at,
                                             const std::optional<std::string>& condition, const std::string& arm) {
        return condition ? guard + *condition + arm + "/" : branch(at, arm);
    };
    switch (stmt.kind) {
    case SK::Block:
        collectGuardedAssignments(stmt.as<slang::ast::BlockStatement>().body, guard, writes, guards);
        return;
    case SK::List:
        for (const auto* child : stmt.as<slang::ast::StatementList>().list)
            if (child)
                collectGuardedAssignments(*child, guard, writes, guards);
        return;
    case SK::Conditional: {
        const auto& cond = stmt.as<slang::ast::ConditionalStatement>();
        if (const auto known = constantBranch(cond)) {
            if (const auto* taken = *known ? &cond.ifTrue : cond.ifFalse)
                collectGuardedAssignments(*taken, guard, writes, guards);
            return;
        }
        const auto key = cond.conditions.size() == 1 && !cond.conditions[0].pattern
                             ? guardExprKey(*cond.conditions[0].expr)
                             : std::nullopt;
        collectGuardedAssignments(cond.ifTrue, conditionBranch(stmt, key, "t"), writes, guards);
        if (cond.ifFalse)
            collectGuardedAssignments(*cond.ifFalse, conditionBranch(stmt, key, "f"), writes, guards);
        return;
    }
    case SK::Case: {
        const auto& caseStmt = stmt.as<slang::ast::CaseStatement>();
        if (const auto taken = constantArm(caseStmt)) {
            if (*taken)
                collectGuardedAssignments(**taken, guard, writes, guards);
            return;
        }
        const auto selector = guardExprKey(caseStmt.expr);
        // An arm's enable is its labels minus every label an earlier arm
        // (or, for default, any arm) already claimed: two default arms
        // over one selector with different explicit labels are different
        // enables. Unserializable labels fall back to statement identity.
        auto labelsOf = [](const auto& item) -> std::optional<std::vector<std::string>> {
            std::vector<std::string> labels;
            for (const auto* itemExpr : item.expressions) {
                const auto label = guardExprKey(*itemExpr);
                if (!label)
                    return std::nullopt;
                labels.push_back(*label);
            }
            std::sort(labels.begin(), labels.end());
            return labels;
        };
        std::vector<std::string> excluded;
        bool excludedKnown = true;
        for (size_t i = 0; i < caseStmt.items.size(); ++i) {
            const auto labels = labelsOf(caseStmt.items[i]);
            std::optional<std::string> key;
            if (selector && labels && excludedKnown) {
                key = "case" + std::to_string(static_cast<int>(caseStmt.condition)) + "(" + *selector + ")=";
                for (const auto& label : *labels)
                    *key += label + ",";
                *key += ";excluded=";
                for (const auto& label : excluded)
                    *key += label + ",";
            }
            collectGuardedAssignments(*caseStmt.items[i].stmt, conditionBranch(stmt, key, "t"), writes, guards);
            if (labels)
                excluded.insert(excluded.end(), labels->begin(), labels->end());
            else
                excludedKnown = false;
            std::sort(excluded.begin(), excluded.end());
        }
        if (caseStmt.defaultCase) {
            std::optional<std::string> key;
            if (selector && excludedKnown) {
                key = "case" + std::to_string(static_cast<int>(caseStmt.condition)) + "(" + *selector +
                      ")=default;excluded=";
                for (const auto& label : excluded)
                    *key += label + ",";
            }
            collectGuardedAssignments(*caseStmt.defaultCase, conditionBranch(stmt, key, "t"), writes, guards);
        }
        return;
    }
    case SK::ForLoop:
        collectGuardedAssignments(stmt.as<slang::ast::ForLoopStatement>().body, branch(stmt, "l"), writes, guards);
        return;
    case SK::ForeachLoop:
        collectGuardedAssignments(stmt.as<slang::ast::ForeachLoopStatement>().body, branch(stmt, "l"), writes, guards);
        return;
    default:
        collectAssignments(stmt, writes);
        guards.resize(writes.size(), guard);
        return;
    }
}

struct ResetBranches {
    const slang::ast::Statement* reset = nullptr;
    const slang::ast::Statement* running = nullptr;
    bool split = false; // the outer `if` tests the reset alone
};

static ResetBranches resetBranches(const slang::ast::Statement& body, const AsyncReset* reset) {
    const slang::ast::Statement* running = &body;
    while (running->kind == slang::ast::StatementKind::Block)
        running = &running->as<slang::ast::BlockStatement>().body;
    if (reset && running->kind == slang::ast::StatementKind::Conditional) {
        const auto& cond = running->as<slang::ast::ConditionalStatement>();
        const auto inReset = cond.conditions.size() == 1 && !cond.conditions[0].pattern
                                 ? valueWhileReset(*cond.conditions[0].expr, *reset)
                                 : std::nullopt;
        if (inReset)
            return {*inReset ? &cond.ifTrue : cond.ifFalse, *inReset ? cond.ifFalse : &cond.ifTrue, true};
    }
    return {nullptr, running};
}

static ResetSplitWrites splitAtReset(const slang::ast::Statement& body, const AsyncReset* reset) {
    ResetSplitWrites writes;
    const auto [branch, running, split] = resetBranches(body, reset);
    if (branch)
        collectAssignments(*branch, writes.reset);
    writes.runningBody = running;
    if (running)
        collectGuardedAssignments(*running, {}, writes.running, writes.runningGuard);
    for (const auto& write : writes.reset)
        writes.resetOf[write.lhs_name].push_back(&write);
    for (const auto& write : writes.running)
        writes.runningOf[write.lhs_name].push_back(&write);
    return writes;
}

// The `iff` conditions of an event list.
struct EventEnables {
    std::optional<AsyncReset> other;                   // of two events the one that is not the clock, whatever its name
    std::vector<const slang::ast::Expression*> clock;  // those that can keep a clock edge from the block
    std::vector<const slang::ast::Expression*> others; // of `other`
};

static EventEnables eventEnables(const std::vector<EventInfo>& events, const std::string& clock,
                                 const slang::ast::Symbol& block) {
    EventEnables found;
    slang::ast::EvalContext eval(block);
    if (events.size() == 2)
        for (const auto& event : events)
            if (!event.signal_path.empty() && event.signal_path != clock)
                found.other = AsyncReset{event.signal_path, event.is_posedge};
    for (const auto& event : events) {
        if (!event.enable || event.enable->eval(eval).isTrue())
            continue;
        if (found.other && event.signal_path == found.other->path)
            found.others.push_back(event.enable);
        else if (!found.other || valueWhileReset(*event.enable, *found.other) != false) // `iff rst_n` holds nothing
            found.clock.push_back(event.enable);
    }
    return found;
}

// Adds what decides about the writes of a block besides its if and case conditions: the `iff` of an event, the
// jumps that can skip a write and the limits of a loop.
static void addOuterConditions(const EventEnables& enables, size_t events, const slang::ast::Statement& stmt,
                               std::span<const AssignInfo> writes, std::vector<FFAssignInfo>& assign_infos) {
    using namespace slang::ast;
    if (!enables.clock.empty() || !enables.others.empty()) {
        // The edge of the other event only gets to the reset branch.
        const auto branches = resetBranches(stmt, enables.other ? &*enables.other : nullptr);
        std::vector<AssignInfo> running;
        if (branches.running && (branches.split || events == 1))
            collectAssignments(*branches.running, running);
        for (auto& info : assign_infos) {
            for (const auto* enable : enables.clock)
                info.conditions.push_back(enable);
            if (std::ranges::find(running, info.target, &AssignInfo::target) == running.end())
                for (const auto* enable : enables.others)
                    info.conditions.push_back(enable);
            else
                for (const auto* enable : enables.clock)
                    collectLoadGates(*enable, info.gates);
        }
    }
    struct Outer {
        std::unordered_set<const Expression*> known;
        std::vector<const Expression*> conditions;
    };
    std::unordered_map<const Expression*, Outer> outer; // by target: a task can run twice
    for (const auto& write : writes) {
        auto& [known, conditions] = outer[write.target];
        auto add = [&](const Expression* condition) {
            if (known.insert(condition).second)
                conditions.push_back(condition);
        };
        std::ranges::for_each(write.jumps, add);
        for (size_t i = 0; i < write.path.size(); ++i)
            if (!write.path[i].arm)
                std::ranges::for_each(conditionsOf(write, i).expressions, add);
    }
    for (auto& info : assign_infos)
        if (const auto found = outer.find(info.target); found != outer.end())
            std::ranges::copy(found->second.conditions, std::back_inserter(info.conditions));
}

// An `if` with one arm that only clears some registers while a signal with a reset name has one of its levels.
struct SyncReset {
    const slang::ast::Expression* condition;
    std::vector<std::string> paths;
    std::vector<const slang::ast::Expression*> others; // what clears as well
    std::unordered_map<const slang::ast::ValueSymbol*, BitIntervals> cleared;
};

static bool hasConstantIndices(const slang::ast::Expression& target, const slang::ast::ValueSymbol& variable) {
    slang::ast::EvalContext eval(variable);
    return std::ranges::all_of(indicesOf(target), [&](const auto* index) { return bool(index->eval(eval)); });
}

static bool inUnpackedUnion(const slang::ast::Expression& target) {
    using namespace slang::ast;
    for (const auto* part = &target;;) {
        if (const auto* member = part->as_if<MemberAccessExpression>())
            part = &member->value();
        else if (part->kind == ExpressionKind::ElementSelect || part->kind == ExpressionKind::RangeSelect)
            part = &selectedBase(*part);
        else
            return false;
        if (part->type->isUnpackedUnion())
            return true;
    }
}

static void collectResetTerms(const slang::ast::Expression& cond, SyncReset& reset) {
    using BO = slang::ast::BinaryOperator;
    const auto& e = withoutConversions(cond);
    if (const auto* either = e.as_if<slang::ast::BinaryExpression>();
        either && (either->op == BO::LogicalOr || either->op == BO::BinaryOr)) {
        collectResetTerms(either->left(), reset);
        collectResetTerms(either->right(), reset);
    } else if (auto level = levelWhenTrue(e);
               level && ClockTreeAnalyzer::isResetName(level->path.substr(level->path.rfind('.') + 1)))
        reset.paths.push_back(std::move(level->path));
    else
        reset.others.push_back(&e);
}

static void collectSyncResets(const slang::ast::Statement& stmt, std::vector<SyncReset>& resets) {
    using namespace slang::ast;
    if (const auto* block = stmt.as_if<BlockStatement>())
        return collectSyncResets(block->body, resets);
    if (const auto* list = stmt.as_if<StatementList>()) {
        for (const auto* child : list->list)
            if (child)
                collectSyncResets(*child, resets);
        return;
    }
    const auto* cond = stmt.as_if<ConditionalStatement>();
    if (!cond)
        return;
    collectSyncResets(cond->ifTrue, resets);
    if (cond->ifFalse)
        collectSyncResets(*cond->ifFalse, resets);
    if (cond->conditions.size() != 1 || cond->conditions[0].pattern)
        return;
    const auto& test = *cond->conditions[0].expr;
    SyncReset reset{&test, {}, {}, {}};
    collectResetTerms(test, reset);
    if (reset.paths.empty())
        return;
    auto clears = [&](const Statement* arm) {
        std::vector<AssignInfo> writes;
        if (arm)
            collectAssignments(*arm, writes);
        auto loads = [](const AssignInfo& write) {
            return !write.rhs_signals.empty() || (write.value && !bitsRead(*write.value).empty());
        };
        for (const auto& write : writes) {
            const auto* variable = writtenVariable(*write.target);
            if (!variable || loads(write) || !write.guards.empty() || write.skippable || write.in_loop ||
                !loopCounters(write).empty() || inUnpackedUnion(*write.target) ||
                !hasConstantIndices(*write.target, *variable))
                continue; // this write clears perhaps nothing, or not known bits
            auto& bits = reset.cleared[variable];
            bits = uniteBits(std::move(bits), writtenParts(*write.target));
        }
        for (const auto& write : writes)
            if (loads(write))
                if (const auto it = reset.cleared.find(writtenVariable(*write.target)); it != reset.cleared.end())
                    it->second = subtractBits(it->second, uniteBits({}, writtenParts(*write.target)));
        std::erase_if(reset.cleared, [](const auto& entry) { return entry.second.empty(); });
        return !reset.cleared.empty();
    };
    // `if (rst_n) load else clear` tests the reset alone.
    if (clears(&cond->ifTrue) || (levelWhenTrue(test) && clears(cond->ifFalse)))
        resets.push_back(std::move(reset));
}

// The resets that only keep this flop from its loads: each clears all that the loads write, and no other condition of
// a load reads it.
static std::vector<std::string> clearingResets(const std::vector<SyncReset>& resets,
                                               const std::vector<const FFAssignInfo*>& writes,
                                               const std::vector<const slang::ast::Expression*>& conditions,
                                               BlockVariables& variables) {
    std::vector<std::string> paths;
    auto others = conditions;
    for (const auto& reset : resets) {
        const bool clears = std::ranges::all_of(writes, [&](const FFAssignInfo* write) {
            if (write->rhs_signals.empty() || write->hold)
                return true;
            const auto it = reset.cleared.find(writtenVariable(*write->target));
            return it != reset.cleared.end() &&
                   subtractBits(uniteBits({}, writtenParts(*write->target)), it->second).empty();
        });
        if (!clears || !std::erase(others, reset.condition))
            continue;
        paths.insert(paths.end(), reset.paths.begin(), reset.paths.end());
        others.insert(others.end(), reset.others.begin(), reset.others.end());
    }
    std::vector<std::string> read;
    std::vector<BitsRead> bits;
    if (!paths.empty())
        variables.addReads(others, read, bits);
    std::erase_if(paths, [&](const auto& path) { return std::ranges::find(read, path) != read.end(); });
    return paths;
}

// Keep polarity and reject partial evidence. An OR or a nested condition
// cannot be approximated by the set of signals its expression reads.
static bool collectEnableLevels(const slang::ast::Expression& expr, std::vector<SignalLevel>& levels) {
    using namespace slang::ast;
    if (expr.kind == ExpressionKind::BinaryOp) {
        const auto& op = expr.as<BinaryExpression>();
        if (op.op == BinaryOperator::LogicalAnd || op.op == BinaryOperator::BinaryAnd)
            return collectEnableLevels(op.left(), levels) && collectEnableLevels(op.right(), levels);
    }
    auto level = levelWhenTrue(expr);
    if (!level || std::ranges::any_of(levels, [&](const auto& l) { return l.path == level->path; }))
        return false;
    levels.push_back(std::move(*level));
    return true;
}

static bool containsDirectWrite(const slang::ast::Statement& stmt, const slang::ast::Expression* target) {
    using namespace slang::ast;
    if (stmt.kind == StatementKind::Block)
        return containsDirectWrite(stmt.as<BlockStatement>().body, target);
    if (stmt.kind == StatementKind::List)
        return std::ranges::any_of(stmt.as<StatementList>().list,
                                   [&](auto* child) { return child && containsDirectWrite(*child, target); });
    if (stmt.kind != StatementKind::ExpressionStatement)
        return false;
    const auto& expr = stmt.as<ExpressionStatement>().expr;
    return expr.kind == ExpressionKind::Assignment && &expr.as<AssignmentExpression>().left() == target;
}

static void recordWriteEnable(FFNode& ff, const ResetSplitWrites& block, const std::string& var) {
    using namespace slang::ast;
    const auto& writes = writesOf(block.runningOf, var);
    auto* body = block.runningBody;
    while (body && body->kind == StatementKind::Block)
        body = &body->as<BlockStatement>().body;
    if (!body || body->kind != StatementKind::Conditional || writes.size() != 1)
        return;
    const auto& cond = body->as<ConditionalStatement>();
    const auto* target = writes.front()->target;
    if (!target || cond.conditions.size() != 1 || cond.conditions[0].pattern ||
        !containsDirectWrite(cond.ifTrue, target))
        return;
    if (ff.storage_depth > 1 && target->kind == ExpressionKind::ElementSelect) {
        const auto& index = withoutConversions(target->as<ElementSelectExpression>().selector());
        const auto& base =
            index.kind == ExpressionKind::RangeSelect ? index.as<RangeSelectExpression>().value() : index;
        if (namedSignal(base))
            ff.storage_index = eventSignalPath(base);
    }
    if ((ff.unit_counter || !ff.storage_index.empty()) &&
        !collectEnableLevels(*cond.conditions[0].expr, ff.write_enable))
        ff.write_enable.clear();
}

// FFNode::update_guard for `var`: the branches all its running writes share.
static std::optional<std::string> updateGuard(const ResetSplitWrites& writes, const std::string& var) {
    std::optional<std::string> guard;
    for (const auto* write : writesOf(writes.runningOf, var)) {
        const auto& key = writes.runningGuard[static_cast<size_t>(write - writes.running.data())];
        if (guard && *guard != key)
            return std::nullopt;
        guard = key;
    }
    return guard;
}

static int packedShiftDepth(const ResetSplitWrites& writes, const std::string& var) {
    const auto& loads = writesOf(writes.runningOf, var);
    if (loads.size() != 1 || !loads.front()->assignment || updateGuard(writes, var) != "")
        return 0;
    const auto shift = packedShift(*loads.front()->assignment);
    if (!shift || shift->pipe != loads.front()->target)
        return 0;
    for (const auto* reset : writesOf(writes.resetOf, var))
        if (!reset->rhs_signals.empty())
            return 0;
    return shift->stages;
}

// True when `write` sets all of `reg` at once, not through a stream that can reorder the bits.
static bool writesWholeRegister(const AssignInfo& write, const slang::ast::VariableSymbol& reg) {
    return write.target && write.value && namedSignal(*write.target) == &reg &&
           write.assignment->left().kind != slang::ast::ExpressionKind::Streaming;
}

// A concatenation writes adjacent output slices by construction. Its inputs
// form a permutation only if they partition the whole source register.
static void recordInputSlices(FFNode& ff, const slang::ast::Expression& rhs) {
    using namespace slang::ast;
    const auto* concat = rhs.as_if<ConcatenationExpression>();
    if (!concat || concat->operands().size() < 2 || concat->type->getBitWidth() != static_cast<unsigned>(ff.width))
        return;
    const Symbol* source = nullptr;
    BitIntervals spans;
    for (const auto* part : concat->operands()) {
        const auto span = part ? constantBitSpan(*part) : std::nullopt;
        if (!span || span->total != ff.width)
            return;
        const auto* base = part->kind == ExpressionKind::RangeSelect     ? &part->as<RangeSelectExpression>().value()
                           : part->kind == ExpressionKind::ElementSelect ? &part->as<ElementSelectExpression>().value()
                                                                         : nullptr;
        const auto* input = base ? namedSignal(*base) : nullptr;
        if (!input || !base->type->isSimpleBitVector() || (source && source != input))
            return;
        source = input;
        spans.emplace_back(span->lsb, span->lsb + span->width);
    }
    ff.slice_input = source->getHierarchicalPath();
    std::ranges::sort(spans);
    int64_t end = 0;
    for (auto [lo, hi] : spans) {
        if (lo != end) {
            ff.partial_slices = true;
            return;
        }
        end = hi;
    }
    ff.partial_slices = end != ff.width;
}

// FFNode::twisted_ring for `reg`, from the writes of its block. Only the
// asynchronous reset branch may load a constant (it must): a synchronous load
// or clear changes several bits in one clock.
static bool isTwistedRing(const ResetSplitWrites& writes, const std::string& var,
                          const slang::ast::VariableSymbol& reg) {
    using EK = slang::ast::ExpressionKind;
    // The bits of `reg` an expression names, when it is `reg` or a constant select of it.
    auto bitsOfReg = [&reg](const slang::ast::Expression& expr) -> std::optional<BitSpan> {
        const slang::ast::Expression* base = &expr;
        while (base->kind == EK::ElementSelect || base->kind == EK::RangeSelect)
            base = base->kind == EK::ElementSelect ? &base->as<slang::ast::ElementSelectExpression>().value()
                                                   : &base->as<slang::ast::RangeSelectExpression>().value();
        if (namedSignal(*base) != &reg)
            return std::nullopt;
        return constantBitSpan(expr);
    };
    auto invertedOperand = [](const slang::ast::Expression& expr) -> const slang::ast::Expression* {
        if (expr.kind != EK::UnaryOp)
            return nullptr;
        const auto& unary = expr.as<slang::ast::UnaryExpression>();
        return unary.op == slang::ast::UnaryOperator::BitwiseNot || unary.op == slang::ast::UnaryOperator::LogicalNot
                   ? &unary.operand()
                   : nullptr;
    };
    // {q[N-2:0], ~q[N-1]} shifts left, {~q[0], q[N-1:1]} shifts right.
    auto twistedStep = [&](const slang::ast::Expression& value) {
        if (value.kind != EK::Concatenation)
            return false;
        const auto operands = value.as<slang::ast::ConcatenationExpression>().operands();
        if (operands.size() != 2 || !operands[0] || !operands[1])
            return false;
        const auto* headInverted = invertedOperand(*operands[0]);
        const auto* inverted = headInverted ? headInverted : invertedOperand(*operands[1]);
        if (!inverted)
            return false;
        const auto bit = bitsOfReg(*inverted);
        const auto rest = bitsOfReg(headInverted ? *operands[1] : *operands[0]);
        if (!bit || !rest || bit->width != 1 || rest->width + 1 != rest->total)
            return false;
        return headInverted ? bit->lsb == 0 && rest->lsb == 1 : bit->lsb == rest->total - 1 && rest->lsb == 0;
    };
    // At most one place where neighbouring bits differ.
    auto johnsonState = [](const slang::ConstantValue& value) {
        if (!value.isInteger() || value.integer().hasUnknown())
            return false;
        const auto& bits = value.integer();
        int changes = 0;
        for (int32_t i = 1; i < static_cast<int32_t>(bits.getBitWidth()); ++i)
            changes += bits[i].value != bits[i - 1].value;
        return changes <= 1;
    };
    // Without a reset to a Johnson state the ring may start in, and keep, a
    // state that changes several bits per clock.
    slang::ast::EvalContext eval(reg);
    const auto& resets = writesOf(writes.resetOf, var);
    const auto& steps = writesOf(writes.runningOf, var);
    return !resets.empty() && !steps.empty() && std::all_of(resets.begin(), resets.end(), [&](const AssignInfo* write) {
        return writesWholeRegister(*write, reg) && johnsonState(write->value->eval(eval));
    }) && std::all_of(steps.begin(), steps.end(), [&](const AssignInfo* write) {
        return writesWholeRegister(*write, reg) && twistedStep(*write->value);
    });
}

// The right-hand side of the one continuous assignment that drives each
// symbol of an instance body, its generate blocks included (nullptr for a
// symbol more than one assignment, or a part-select, drives).
ContinuousDrivers continuousDrivers(const slang::ast::InstanceBodySymbol& body) {
    using EK = slang::ast::ExpressionKind;
    ContinuousDrivers drivers;
    std::function<void(const slang::ast::Scope&)> walk = [&](const slang::ast::Scope& scope) {
        for (const auto& member : scope.members()) {
            if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
                if (!member.as<slang::ast::GenerateBlockSymbol>().isUninstantiated)
                    walk(member.as<slang::ast::GenerateBlockSymbol>());
            } else if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
                for (const auto* entry : member.as<slang::ast::GenerateBlockArraySymbol>().entries)
                    if (entry && !entry->isUninstantiated)
                        walk(*entry);
            } else if (member.kind == slang::ast::SymbolKind::ContinuousAssign) {
                const auto& expr = member.as<slang::ast::ContinuousAssignSymbol>().getAssignment();
                if (expr.kind != EK::Assignment)
                    continue;
                const auto& assign = expr.as<slang::ast::AssignmentExpression>();
                const slang::ast::Expression* lhs = &withoutConversions(assign.left());
                const bool whole = namedSignal(*lhs) != nullptr;
                while (lhs->kind == EK::ElementSelect || lhs->kind == EK::RangeSelect)
                    lhs = lhs->kind == EK::ElementSelect ? &lhs->as<slang::ast::ElementSelectExpression>().value()
                                                         : &lhs->as<slang::ast::RangeSelectExpression>().value();
                const auto* signal = namedSignal(*lhs);
                if (!signal)
                    continue;
                const auto [it, inserted] = drivers.emplace(signal, &assign.right());
                if (!inserted || !whole)
                    it->second = nullptr;
            }
        }
    };
    walk(body);
    return drivers;
}

// What one continuous assignment or a net declaration drives `symbol` with.
const slang::ast::Expression* driverOf(const slang::ast::Symbol& symbol, const ContinuousDrivers& drivers) {
    if (symbol.kind == slang::ast::SymbolKind::Net)
        if (const auto* init = symbol.as<slang::ast::NetSymbol>().getInitializer())
            return init;
    const auto it = drivers.find(&symbol);
    return it == drivers.end() ? nullptr : it->second;
}

static const slang::ast::Symbol* namedSymbol(const slang::ast::Expression& expr) {
    return namedSignal(withoutConversions(expr));
}

// The symbol `x` of `x + step`, where step is 1 or a 0/1 value (a 1-bit
// signal, zero-extended or `{'0, en}`).
static const slang::ast::Symbol* unitIncrementOf(const slang::ast::Expression& expr, slang::ast::EvalContext& eval) {
    using EK = slang::ast::ExpressionKind;
    auto oneBit = [](const slang::ast::Expression& e) { return e.type && e.type->getBitWidth() == 1; };
    auto unitStep = [&](const slang::ast::Expression& step) {
        const auto& e = withoutConversions(step);
        if (const auto value = e.eval(eval); value.isInteger())
            return value.integer().as<int64_t>() == 1;
        if (oneBit(e))
            return true;
        if (e.kind != EK::Concatenation)
            return false;
        const auto operands = e.as<slang::ast::ConcatenationExpression>().operands();
        return !operands.empty() && operands.back() && oneBit(withoutConversions(*operands.back())) &&
               std::all_of(operands.begin(), operands.end() - 1, [&](const slang::ast::Expression* operand) {
                   const auto value = operand ? operand->eval(eval) : slang::ConstantValue();
                   return value.isInteger() && value.integer().as<int64_t>() == 0;
               });
    };
    const auto& e = withoutConversions(expr);
    if (e.kind != EK::BinaryOp || e.as<slang::ast::BinaryExpression>().op != slang::ast::BinaryOperator::Add)
        return nullptr;
    const auto& add = e.as<slang::ast::BinaryExpression>();
    if (const auto* x = namedSymbol(add.left()); x && unitStep(add.right()))
        return x;
    if (const auto* x = namedSymbol(add.right()); x && unitStep(add.left()))
        return x;
    return nullptr;
}

// FFNode::unit_counter for `reg`: every write outside the asynchronous
// reset (which loads a constant) loads `reg + step`, directly or through a
// net or variable one continuous assignment drives with it.
static bool isUnitCounter(const ResetSplitWrites& writes, const std::string& var, const slang::ast::VariableSymbol& reg,
                          const ContinuousDrivers& drivers) {
    slang::ast::EvalContext eval(reg);
    const auto& resets = writesOf(writes.resetOf, var);
    const auto& steps = writesOf(writes.runningOf, var);
    return !steps.empty() && std::all_of(resets.begin(), resets.end(), [&](const AssignInfo* write) {
        const auto value = writesWholeRegister(*write, reg) ? write->value->eval(eval) : slang::ConstantValue();
        return value.isInteger() && !value.integer().hasUnknown();
    }) && std::all_of(steps.begin(), steps.end(), [&](const AssignInfo* write) {
        if (!writesWholeRegister(*write, reg))
            return false;
        const auto* next = namedSymbol(*write->value);
        const auto* driver = next ? driverOf(*next, drivers) : nullptr;
        return unitIncrementOf(driver ? *driver : *write->value, eval) == &reg;
    });
}

// FFNode::reset_value for `var`: the one constant its asynchronous-reset
// writes load into the whole of `reg`.
static std::optional<uint64_t> resetValueOf(const ResetSplitWrites& writes, const std::string& var,
                                            const slang::ast::VariableSymbol& reg) {
    slang::ast::EvalContext eval(reg);
    std::optional<uint64_t> value;
    for (const auto* write : writesOf(writes.resetOf, var)) {
        const auto constant = writesWholeRegister(*write, reg) ? write->value->eval(eval) : slang::ConstantValue();
        const auto bits =
            constant.isInteger() && !constant.integer().hasUnknown() ? constant.integer().as<uint64_t>() : std::nullopt;
        if (!bits || (value && *value != *bits))
            return std::nullopt;
        value = bits;
    }
    return value;
}

static bool hasConstantReset(const ResetSplitWrites& writes, const std::string& var,
                             const slang::ast::VariableSymbol& reg) {
    const auto& asserted = writesOf(writes.resetOf, var);
    return writes.runningOf.contains(var) && asserted.size() == 1 && asserted.front()->guards.empty() &&
           !asserted.front()->in_loop && resetValueOf(writes, var, reg).has_value();
}

// A zero OR/XOR or an all-ones AND passes its binary input unchanged.
// Keep the full operand widths and reject casts, selects and arithmetic.
static FFNode::MaskedCopy maskedCopyInput(const ResetSplitWrites& writes, const std::string& var,
                                          const slang::ast::VariableSymbol& reg,
                                          const std::vector<std::string>& unstated) {
    using namespace slang::ast;
    const auto& loads = writesOf(writes.runningOf, var);
    if (loads.size() != 1 || updateGuard(writes, var) != "" || !writesWholeRegister(*loads[0], reg))
        return {};
    const auto* a = loads[0]->assignment;
    if (!a || !loads[0]->guards.empty() || loads[0]->in_loop || !a->isNonBlocking() || a->timingControl ||
        a->isCompound() || &a->left() != loads[0]->target)
        return {};
    if (!reg.getType().isSimpleBitVector())
        return {};
    const auto width = reg.getType().getBitWidth();
    auto bitwise = [](const BinaryExpression& op) {
        return op.op == BinaryOperator::BinaryXor || op.op == BinaryOperator::BinaryOr ||
               op.op == BinaryOperator::BinaryAnd;
    };
    FFNode::MaskedCopy result;
    unsigned unsafeWidth = 0;
    auto mark = [&](int lo, int hi, bool inverted = false) {
        if (hi <= lo)
            return;
        if (!inverted)
            unsafeWidth += hi - lo;
        auto& ranges = result.affected;
        if (!ranges.empty() && ranges.back().hi == lo && ranges.back().inverted == inverted)
            ranges.back().hi = hi;
        else
            ranges.push_back({lo, hi, inverted});
    };
    auto mixed = [&] { return unsafeWidth > 0 && unsafeWidth < width; };
    // The same mask can be written with the operation inside a slice.
    // Every slice, including the operated one, must occupy its original lanes.
    if (const auto* concat = a->right().as_if<ConcatenationExpression>()) {
        if (concat->operands().size() < 2 || concat->type->getBitWidth() != width)
            return {};
        const Symbol* source = nullptr;
        int offset = 0;
        for (const auto* part : std::views::reverse(concat->operands())) {
            const auto* slice = part;
            if (const auto* op = part->as_if<BinaryExpression>()) {
                if (!bitwise(*op))
                    return {};
                const bool first = namedSignal(op->left()) != nullptr;
                const auto& control = first ? op->left() : op->right();
                slice = first ? &op->right() : &op->left();
                if (!namedSignal(control) || control.type->getBitWidth() != part->type->getBitWidth())
                    return {};
                mark(offset, offset + part->type->getBitWidth());
            }
            const auto span = constantBitSpan(*slice);
            const auto* input = targetSignal(*slice);
            if (!span || span->total != width || span->lsb != offset || span->width != part->type->getBitWidth() ||
                !input || input->kind != SymbolKind::Variable || input == &reg || (source && source != input))
                return {};
            source = input;
            offset += span->width;
        }
        if (!mixed() || !source || offset != static_cast<int>(width))
            return {};
        result.input = source->getHierarchicalPath();
        if (std::ranges::find(unstated, result.input) == unstated.end())
            return result;
        return {};
    }
    const auto* op = a->right().as_if<BinaryExpression>();
    if (!op || !bitwise(*op))
        return {};
    for (bool swap : {false, true}) {
        const auto* input = namedSignal(swap ? op->right() : op->left());
        const auto* mask = (swap ? op->left() : op->right()).as_if<ConcatenationExpression>();
        if (!input || !mask || input->kind != SymbolKind::Variable || input == &reg ||
            !input->getType().isSimpleBitVector() || input->getType().getBitWidth() != width ||
            mask->type->getBitWidth() != width)
            continue;
        int offset = 0;
        const bool identity = op->op == BinaryOperator::BinaryAnd;
        const bool invert = op->op == BinaryOperator::BinaryXor;
        for (const auto* part : std::views::reverse(mask->operands())) {
            const int size = static_cast<int>(part->type->getBitWidth());
            const auto* literal = part->as_if<IntegerLiteral>();
            if (!literal || literal->isDeclaredUnsized || literal->getValue().hasUnknown()) {
                mark(offset, offset + size);
            } else {
                const auto& value = literal->getValue();
                const auto ones = value.countOnes();
                if (ones == 0 || ones == value.getBitWidth()) {
                    if ((ones != 0) != identity)
                        mark(offset, offset + size, invert);
                } else {
                    for (int bit = 0; bit < size; ++bit) {
                        if (value[bit].value != identity)
                            mark(offset + bit, offset + bit + 1, invert);
                    }
                }
            }
            offset += size;
        }
        result.input = input->getHierarchicalPath();
        if (mixed() && std::ranges::find(unstated, result.input) == unstated.end())
            return result;
        return {};
    }
    return {};
}

// A reset release chain starts with a constant transition and continues
// through unconditional copies. A gated clear or a blocking update can
// let the second stage see an uncontrolled value on the release edge.
static std::optional<FFNode::ResetStage> resetStage(const ResetSplitWrites& writes, const std::string& var, bool copy) {
    const auto& asserted = writesOf(writes.resetOf, var);
    const auto& loads = writesOf(writes.runningOf, var);
    auto direct = [](const AssignInfo* write) {
        return write->assignment && write->assignment->isNonBlocking() && !write->assignment->timingControl &&
               !write->assignment->isCompound() && !write->in_loop && write->guards.empty() && write->value;
    };
    if (asserted.size() != 1 || !direct(asserted.front()) || loads.size() != 1 || !direct(loads.front()) ||
        updateGuard(writes, var) != "")
        return std::nullopt;
    slang::ast::EvalContext eval(*targetSignal(*loads.front()->target));
    const auto reset = asserted.front()->value->eval(eval);
    if (!reset.isInteger() || reset.integer().hasUnknown())
        return std::nullopt;
    FFNode::ResetStage stage{reset.isTrue(), {}, {}};
    if (copy) {
        stage.input = eventSignalPath(*loads.front()->value);
        if (stage.input.empty())
            return std::nullopt;
    } else {
        const auto load = loads.front()->value->eval(eval);
        if (!load.isInteger() || load.integer().hasUnknown() || load.isTrue() == stage.asserted_value)
            return std::nullopt;
    }
    return stage;
}

// An unnamed second edge is not enough to infer a reset. Check its
// asserted branch separately, leaving the classifier's data model intact.
static std::optional<AsyncReset> asyncGuard(const slang::ast::TimingControl& timing, const std::string& clockPath,
                                            const slang::ast::Scope& scope) {
    using namespace slang::ast;
    const auto* list = timing.as_if<EventListControl>();
    if (!list || list->events.size() != 2 || clockPath.empty())
        return std::nullopt;
    std::optional<AsyncReset> guard;
    for (const auto* event : list->events) {
        const auto* control = event->as_if<SignalEventControl>();
        const auto* edge = control ? &clock_detail::clockEvent(*control) : nullptr;
        if (!edge || (edge->edge != EdgeKind::PosEdge && edge->edge != EdgeKind::NegEdge) ||
            !edge->expr.type->isScalar())
            return std::nullopt;
        auto info = parseSignalEvent(*edge, scope);
        if (info.signal_path == clockPath)
            continue; // an `iff` here does not hold back the other event
        if (info.signal_path.empty() || info.enable || guard)
            return std::nullopt;
        guard = AsyncReset{std::move(info.signal_path), info.is_posedge};
    }
    return guard;
}

// FFNode::counter_next for `var`: the net or variable every running write
// loads, when they all load the same one.
static std::string counterNextOf(const ResetSplitWrites& writes, const std::string& var) {
    const slang::ast::Symbol* next = nullptr;
    for (const auto* write : writesOf(writes.runningOf, var)) {
        const auto* symbol = namedSymbol(*write->value);
        if (!symbol || (next && next != symbol))
            return {};
        next = symbol;
    }
    return next ? next->getHierarchicalPath() : std::string{};
}

// A pure conversion function or expression (`dec2gray(b)`,
// `{b[MSB], ^b}`) evaluated on concrete inputs, so the gray proof
// below can check the one-bit-change property over every input
// instead of trusting a name or one expression shape. The evaluator
// is deliberately small and fails closed: only formals, locals and
// the return variable are in scope (a read of anything else must be
// an elaboration constant, a write to anything else fails), a local
// read before it is assigned fails, and unsupported expressions or
// statements fail. A failed evaluation is no proof, never a guess.
struct PureValue {
    uint64_t bits = 0;
    int width = 0;
};

static uint64_t pureMask(int width) {
    return width >= 64 ? ~uint64_t{0} : (uint64_t{1} << width) - 1;
}

static uint64_t pureExtend(PureValue value, int width, bool signExtend) {
    uint64_t bits = value.bits & pureMask(value.width);
    if (signExtend && width > value.width && value.width > 0 && (bits >> (value.width - 1)) & 1)
        bits |= pureMask(width) & ~pureMask(value.width);
    return bits & pureMask(width);
}

struct PureEnv {
    // Declared formals, locals and the return variable; nullopt is
    // declared but not yet assigned.
    std::unordered_map<const slang::ast::Symbol*, std::optional<PureValue>> vars;
    const slang::ast::Symbol* returnVar = nullptr;
    std::optional<uint64_t> returned;
    // The current left-hand value a compound assignment's right-hand
    // side reads through an LValueReference placeholder.
    std::optional<PureValue> lvalueRef;
};

struct PureEvaluator {
    slang::ast::EvalContext& eval;
    int budget = 100000;
    int callDepth = 0;

    bool spend() { return --budget >= 0; }

    static int widthOf(const slang::ast::Expression& expr) {
        if (!expr.type || !expr.type->isIntegral())
            return 0;
        const auto width = expr.type->getBitWidth();
        return width >= 1 && width <= 64 ? static_cast<int>(width) : 0;
    }

    std::optional<PureValue> constantOf(const slang::ast::Expression& expr) {
        const int width = widthOf(expr);
        if (!width)
            return std::nullopt;
        const auto value = expr.eval(eval);
        if (!value.isInteger() || value.integer().hasUnknown())
            return std::nullopt;
        const auto bits = value.integer().as<uint64_t>();
        if (!bits)
            return std::nullopt;
        return PureValue{*bits & pureMask(width), width};
    }

    // Bit offset of `index` from the LSB of a packed value of `type`.
    static std::optional<int> bitOffset(const slang::ast::Type& type, int64_t index) {
        if (!type.isIntegral() || !type.hasFixedRange())
            return std::nullopt;
        const auto range = type.getFixedRange();
        // Element indices are bit offsets only for a single-bit stride.
        if (range.width() != type.getBitWidth() || index < range.lower() || index > range.upper())
            return std::nullopt;
        const int64_t offset = range.left >= range.right ? index - range.right : range.right - index;
        return static_cast<int>(offset);
    }

    std::optional<PureValue> applyBinary(slang::ast::BinaryOperator op, PureValue left, PureValue right, int width,
                                         bool signedOperands) {
        using BO = slang::ast::BinaryOperator;
        const uint64_t mask = pureMask(width);
        const uint64_t l = pureExtend(left, width, signedOperands);
        const uint64_t r = pureExtend(right, width, signedOperands);
        auto result = [&](uint64_t bits) { return std::optional<PureValue>{PureValue{bits & mask, width}}; };
        auto boolean = [&](bool value) { return std::optional<PureValue>{PureValue{value ? 1u : 0u, 1}}; };
        auto asSigned = [](uint64_t bits, int w) -> int64_t {
            if (w >= 64)
                return static_cast<int64_t>(bits);
            return (bits >> (w - 1)) & 1 ? static_cast<int64_t>(bits | ~pureMask(w)) : static_cast<int64_t>(bits);
        };
        switch (op) {
        case BO::Add:
            return result(l + r);
        case BO::Subtract:
            return result(l - r);
        case BO::Multiply:
            return result(l * r);
        case BO::Divide:
            if (signedOperands || r == 0)
                return std::nullopt;
            return result(l / r);
        case BO::Mod:
            if (signedOperands || r == 0)
                return std::nullopt;
            return result(l % r);
        case BO::Power: {
            // The exponent is self-determined: never truncate it to
            // the result width.
            const uint64_t exponent = right.bits & pureMask(right.width);
            if (signedOperands || exponent > 64)
                return std::nullopt;
            uint64_t bits = 1;
            for (uint64_t i = 0; i < exponent; ++i)
                bits = (bits * l) & mask;
            return result(bits);
        }
        case BO::BinaryAnd:
            return result(l & r);
        case BO::BinaryOr:
            return result(l | r);
        case BO::BinaryXor:
            return result(l ^ r);
        case BO::BinaryXnor:
            return result(~(l ^ r));
        case BO::Equality:
        case BO::CaseEquality:
            return boolean(l == r);
        case BO::Inequality:
        case BO::CaseInequality:
            return boolean(l != r);
        case BO::GreaterThanEqual:
            return boolean(signedOperands ? asSigned(l, width) >= asSigned(r, width) : l >= r);
        case BO::GreaterThan:
            return boolean(signedOperands ? asSigned(l, width) > asSigned(r, width) : l > r);
        case BO::LessThanEqual:
            return boolean(signedOperands ? asSigned(l, width) <= asSigned(r, width) : l <= r);
        case BO::LessThan:
            return boolean(signedOperands ? asSigned(l, width) < asSigned(r, width) : l < r);
        case BO::LogicalAnd:
            return boolean(l != 0 && r != 0);
        case BO::LogicalOr:
            return boolean(l != 0 || r != 0);
        case BO::LogicalImplication:
            return boolean(l == 0 || r != 0);
        case BO::LogicalEquivalence:
            return boolean((l != 0) == (r != 0));
        case BO::LogicalShiftLeft:
        case BO::ArithmeticShiftLeft:
        case BO::LogicalShiftRight:
        case BO::ArithmeticShiftRight: {
            // The shift count is self-determined: b >> 4 on a 2-bit
            // b shifts by 4, not by the 2-bit truncation of 4.
            const uint64_t shift = right.bits & pureMask(right.width);
            if (op == BO::LogicalShiftLeft || op == BO::ArithmeticShiftLeft)
                return result(shift >= 64 ? 0 : l << shift);
            if (op == BO::LogicalShiftRight)
                return result(shift >= 64 ? 0 : l >> shift);
            if (shift >= 64)
                return result(signedOperands && asSigned(l, width) < 0 ? mask : 0);
            const uint64_t bits = l >> shift;
            if (signedOperands && width > 0 && (l >> (width - 1)) & 1 && shift > 0)
                return result(bits | (mask & ~pureMask(width - static_cast<int>(std::min<uint64_t>(shift, width)))));
            return result(bits);
        }
        default:
            return std::nullopt;
        }
    }

    struct LValue {
        const slang::ast::Symbol* symbol;
        int offset;
        int width;
        int baseWidth;
    };

    std::optional<LValue> lvalueOf(const slang::ast::Expression& expr, PureEnv& env) {
        using EK = slang::ast::ExpressionKind;
        const auto& e = withoutConversions(expr);
        if (e.kind == EK::NamedValue) {
            const auto& symbol = e.as<slang::ast::NamedValueExpression>().symbol;
            if (!env.vars.contains(&symbol))
                return std::nullopt;
            const int width = widthOf(e);
            return width ? std::optional<LValue>{LValue{&symbol, 0, width, width}} : std::nullopt;
        }
        if (e.kind != EK::ElementSelect && e.kind != EK::RangeSelect)
            return std::nullopt;
        const auto& base = e.kind == EK::ElementSelect ? e.as<slang::ast::ElementSelectExpression>().value()
                                                       : e.as<slang::ast::RangeSelectExpression>().value();
        const auto& named = withoutConversions(base);
        if (named.kind != EK::NamedValue || !base.type)
            return std::nullopt;
        const auto& symbol = named.as<slang::ast::NamedValueExpression>().symbol;
        if (!env.vars.contains(&symbol))
            return std::nullopt;
        const int baseWidth = widthOf(base);
        if (!baseWidth)
            return std::nullopt;
        if (e.kind == EK::ElementSelect) {
            const auto index = value(e.as<slang::ast::ElementSelectExpression>().selector(), env);
            if (!index)
                return std::nullopt;
            const auto offset = bitOffset(*base.type, static_cast<int64_t>(index->bits));
            return offset ? std::optional<LValue>{LValue{&symbol, *offset, 1, baseWidth}} : std::nullopt;
        }
        const auto& select = e.as<slang::ast::RangeSelectExpression>();
        const auto left = value(select.left(), env);
        const auto right = value(select.right(), env);
        if (!left || !right)
            return std::nullopt;
        const int64_t first = static_cast<int64_t>(left->bits);
        const int64_t second = static_cast<int64_t>(right->bits);
        int64_t lowIndex = 0;
        int64_t highIndex = 0;
        switch (select.getSelectionKind()) {
        case slang::ast::RangeSelectionKind::Simple:
            lowIndex = std::min(first, second);
            highIndex = std::max(first, second);
            break;
        case slang::ast::RangeSelectionKind::IndexedUp:
            lowIndex = first;
            highIndex = first + second - 1;
            break;
        case slang::ast::RangeSelectionKind::IndexedDown:
            lowIndex = first - second + 1;
            highIndex = first;
            break;
        }
        const auto lowOffset = bitOffset(*base.type, lowIndex);
        const auto highOffset = bitOffset(*base.type, highIndex);
        if (!lowOffset || !highOffset)
            return std::nullopt;
        const int offset = std::min(*lowOffset, *highOffset);
        const int width = std::abs(*highOffset - *lowOffset) + 1;
        return LValue{&symbol, offset, width, baseWidth};
    }

    std::optional<PureValue> readLValue(const LValue& target, PureEnv& env) {
        const auto it = env.vars.find(target.symbol);
        if (it == env.vars.end() || !it->second)
            return std::nullopt;
        return PureValue{(it->second->bits >> target.offset) & pureMask(target.width), target.width};
    }

    std::optional<PureValue> assign(const slang::ast::AssignmentExpression& expr, PureEnv& env) {
        if (expr.isNonBlocking() || expr.timingControl)
            return std::nullopt;
        const auto target = lvalueOf(expr.left(), env);
        if (!target)
            return std::nullopt;
        // A compound assignment's right-hand side already contains the
        // operation, reading the current left-hand value through an
        // LValueReference placeholder; supply it and do not apply the
        // operator again. Without the placeholder, apply it here.
        bool placeholder = false;
        if (expr.op)
            expr.right().visit(slang::ast::makeVisitor(
                [&](auto&, const slang::ast::LValueReferenceExpression&) { placeholder = true; }));
        std::optional<PureValue> current;
        if (expr.op) {
            current = readLValue(*target, env);
            if (!current)
                return std::nullopt;
        }
        const auto savedRef = env.lvalueRef;
        if (placeholder)
            env.lvalueRef = current;
        const auto rhs = value(expr.right(), env);
        env.lvalueRef = savedRef;
        if (!rhs)
            return std::nullopt;
        uint64_t bits = pureExtend(*rhs, target->width, expr.right().type && expr.right().type->isSigned());
        if (expr.op && !placeholder) {
            const auto combined = applyBinary(*expr.op, *current, PureValue{bits, target->width}, target->width,
                                              expr.left().type && expr.left().type->isSigned() && expr.right().type &&
                                                  expr.right().type->isSigned());
            if (!combined)
                return std::nullopt;
            bits = combined->bits;
        }
        if (target->offset == 0 && target->width == target->baseWidth) {
            env.vars[target->symbol] = PureValue{bits, target->baseWidth};
        } else {
            const auto current = readLValue(LValue{target->symbol, 0, target->baseWidth, target->baseWidth}, env);
            if (!current)
                return std::nullopt;
            const uint64_t field = pureMask(target->width) << target->offset;
            env.vars[target->symbol] =
                PureValue{(current->bits & ~field) | ((bits << target->offset) & field), target->baseWidth};
        }
        return PureValue{bits, target->width};
    }

    std::optional<PureValue> call(const slang::ast::CallExpression& expr, PureEnv& env) {
        if (expr.isSystemCall()) {
            // Elaboration queries only; anything else ($random, $display)
            // is not a pure conversion.
            static constexpr std::string_view kQueries[] = {"$clog2", "$bits", "$size",      "$left",      "$right",
                                                            "$low",   "$high", "$increment", "$dimensions"};
            const auto name = expr.getSubroutineName();
            if (std::find(std::begin(kQueries), std::end(kQueries), name) == std::end(kQueries))
                return std::nullopt;
            return constantOf(expr);
        }
        const auto* sub = std::get<0>(expr.subroutine);
        if (!sub || expr.thisClass() || sub->subroutineKind != slang::ast::SubroutineKind::Function || callDepth >= 8)
            return std::nullopt;
        const int returnWidth =
            sub->getReturnType().isIntegral() ? static_cast<int>(sub->getReturnType().getBitWidth()) : 0;
        if (returnWidth < 1 || returnWidth > 64)
            return std::nullopt;
        const auto formals = sub->getArguments();
        const auto actuals = expr.arguments();
        if (actuals.size() > formals.size())
            return std::nullopt;
        PureEnv frame;
        frame.returnVar = sub->returnValVar;
        if (sub->returnValVar)
            frame.vars[sub->returnValVar] = std::nullopt;
        for (size_t i = 0; i < formals.size(); ++i) {
            const auto* formal = formals[i];
            if (formal->direction != slang::ast::ArgumentDirection::In || !formal->getType().isIntegral())
                return std::nullopt;
            const int formalWidth = static_cast<int>(formal->getType().getBitWidth());
            if (formalWidth < 1 || formalWidth > 64)
                return std::nullopt;
            const slang::ast::Expression* actual = i < actuals.size() ? actuals[i] : nullptr;
            if (!actual || actual->kind == slang::ast::ExpressionKind::EmptyArgument)
                actual = formal->getDefaultValue();
            if (!actual)
                return std::nullopt;
            const auto arg = value(*actual, env);
            if (!arg)
                return std::nullopt;
            frame.vars[formal] =
                PureValue{pureExtend(*arg, formalWidth, actual->type && actual->type->isSigned()), formalWidth};
            if (const auto* merged = formal->getMergedVariable())
                frame.vars[merged] = frame.vars[formal];
        }
        // Locals declared at the top of the function body are scope
        // members, not declaration statements; declare them in the
        // frame (uninitialized, or with their initializer, which an
        // automatic function runs at entry). A static initializer
        // runs once and is not reproduced.
        for (const auto& member : sub->members()) {
            if (member.kind != slang::ast::SymbolKind::Variable || frame.vars.contains(&member))
                continue;
            const auto& local = member.as<slang::ast::VariableSymbol>();
            if (!local.getType().isIntegral() || local.getType().getBitWidth() > 64)
                continue;
            const auto* initializer = local.getInitializer();
            if (!initializer) {
                frame.vars[&member] = std::nullopt;
                continue;
            }
            if (local.lifetime == slang::ast::VariableLifetime::Static)
                return std::nullopt;
            const auto init = value(*initializer, frame);
            if (!init)
                return std::nullopt;
            const int localWidth = static_cast<int>(local.getType().getBitWidth());
            frame.vars[&member] = PureValue{
                pureExtend(*init, localWidth, initializer->type && initializer->type->isSigned()), localWidth};
        }
        ++callDepth;
        const Flow flow = exec(sub->getBody(), frame);
        --callDepth;
        if (flow == Flow::Fail || flow == Flow::Break || flow == Flow::Continue)
            return std::nullopt;
        if (frame.returned)
            return PureValue{*frame.returned & pureMask(returnWidth), returnWidth};
        if (sub->returnValVar) {
            const auto it = frame.vars.find(sub->returnValVar);
            if (it != frame.vars.end() && it->second)
                return PureValue{it->second->bits & pureMask(returnWidth), returnWidth};
        }
        return std::nullopt;
    }

    std::optional<PureValue> value(const slang::ast::Expression& expr, PureEnv& env) {
        using EK = slang::ast::ExpressionKind;
        if (!spend())
            return std::nullopt;
        const int width = widthOf(expr);
        switch (expr.kind) {
        case EK::IntegerLiteral:
        case EK::UnbasedUnsizedIntegerLiteral:
            return constantOf(expr);
        case EK::NamedValue:
        case EK::HierarchicalValue: {
            const auto& symbol = *namedSignal(expr);
            if (const auto it = env.vars.find(&symbol); it != env.vars.end())
                return it->second;
            if (symbol.kind == slang::ast::SymbolKind::Parameter || symbol.kind == slang::ast::SymbolKind::EnumValue)
                return constantOf(expr);
            return std::nullopt;
        }
        case EK::Conversion: {
            const auto& conversion = expr.as<slang::ast::ConversionExpression>();
            const auto operand = value(conversion.operand(), env);
            if (!operand || !width)
                return std::nullopt;
            return PureValue{
                pureExtend(*operand, width, conversion.operand().type && conversion.operand().type->isSigned()), width};
        }
        case EK::Assignment:
            return assign(expr.as<slang::ast::AssignmentExpression>(), env);
        case EK::LValueReference:
            return env.lvalueRef;
        case EK::Call:
            return call(expr.as<slang::ast::CallExpression>(), env);
        case EK::UnaryOp: {
            const auto& unary = expr.as<slang::ast::UnaryExpression>();
            using UO = slang::ast::UnaryOperator;
            if (unary.op == UO::Preincrement || unary.op == UO::Predecrement || unary.op == UO::Postincrement ||
                unary.op == UO::Postdecrement) {
                const auto target = lvalueOf(unary.operand(), env);
                const auto current = target ? readLValue(*target, env) : std::nullopt;
                if (!target || !current)
                    return std::nullopt;
                const uint64_t delta = unary.op == UO::Preincrement || unary.op == UO::Postincrement ? 1 : ~uint64_t{0};
                const uint64_t updated = (current->bits + delta) & pureMask(target->width);
                // Whole-variable targets only: a bit-select increment
                // would need the splice `assign` does.
                if (target->offset != 0 || target->width != target->baseWidth)
                    return std::nullopt;
                env.vars[target->symbol] = PureValue{updated, target->baseWidth};
                const bool post = unary.op == UO::Postincrement || unary.op == UO::Postdecrement;
                return PureValue{post ? current->bits : updated, target->width};
            }
            const auto operand = value(unary.operand(), env);
            if (!operand || !width)
                return std::nullopt;
            const uint64_t bits = pureExtend(*operand, width, unary.operand().type && unary.operand().type->isSigned());
            switch (unary.op) {
            case UO::Plus:
                return PureValue{bits, width};
            case UO::Minus:
                return PureValue{(~bits + 1) & pureMask(width), width};
            case UO::BitwiseNot:
                return PureValue{~bits & pureMask(width), width};
            case UO::LogicalNot:
                return PureValue{operand->bits == 0 ? 1u : 0u, 1};
            case UO::BitwiseAnd:
                return PureValue{operand->bits == pureMask(operand->width) ? 1u : 0u, 1};
            case UO::BitwiseNand:
                return PureValue{operand->bits == pureMask(operand->width) ? 0u : 1u, 1};
            case UO::BitwiseOr:
                return PureValue{operand->bits != 0 ? 1u : 0u, 1};
            case UO::BitwiseNor:
                return PureValue{operand->bits != 0 ? 0u : 1u, 1};
            case UO::BitwiseXor:
                return PureValue{static_cast<uint64_t>(std::popcount(operand->bits) & 1), 1};
            case UO::BitwiseXnor:
                return PureValue{static_cast<uint64_t>(!(std::popcount(operand->bits) & 1)), 1};
            default:
                return std::nullopt;
            }
        }
        case EK::BinaryOp: {
            const auto& binary = expr.as<slang::ast::BinaryExpression>();
            using BO = slang::ast::BinaryOperator;
            if (binary.op == BO::LogicalAnd || binary.op == BO::LogicalOr) {
                const auto left = value(binary.left(), env);
                if (!left)
                    return std::nullopt;
                if (binary.op == BO::LogicalAnd && left->bits == 0)
                    return PureValue{0, 1};
                if (binary.op == BO::LogicalOr && left->bits != 0)
                    return PureValue{1, 1};
                const auto right = value(binary.right(), env);
                return right ? std::optional<PureValue>{PureValue{right->bits != 0 ? 1u : 0u, 1}} : std::nullopt;
            }
            const auto left = value(binary.left(), env);
            const auto right = value(binary.right(), env);
            if (!left || !right)
                return std::nullopt;
            const bool shift = binary.op == BO::LogicalShiftLeft || binary.op == BO::ArithmeticShiftLeft ||
                               binary.op == BO::LogicalShiftRight || binary.op == BO::ArithmeticShiftRight;
            const bool signedOperands = binary.left().type && binary.left().type->isSigned() &&
                                        (shift || (binary.right().type && binary.right().type->isSigned()));
            const bool comparison =
                slang::ast::OpInfo::isComparison(binary.op) || slang::ast::OpInfo::isRelational(binary.op);
            const int operandWidth = comparison ? std::max(left->width, right->width) : width;
            if (!operandWidth)
                return std::nullopt;
            return applyBinary(binary.op, *left, *right, operandWidth, signedOperands);
        }
        case EK::ConditionalOp: {
            const auto& conditional = expr.as<slang::ast::ConditionalExpression>();
            if (conditional.conditions.size() != 1 || conditional.conditions[0].pattern || !width)
                return std::nullopt;
            const auto cond = value(*conditional.conditions[0].expr, env);
            if (!cond)
                return std::nullopt;
            const auto& branch = cond->bits != 0 ? conditional.left() : conditional.right();
            const auto selected = value(branch, env);
            if (!selected)
                return std::nullopt;
            return PureValue{pureExtend(*selected, width, branch.type && branch.type->isSigned()), width};
        }
        case EK::Concatenation: {
            uint64_t bits = 0;
            int total = 0;
            for (const auto* operand : expr.as<slang::ast::ConcatenationExpression>().operands()) {
                const auto part = value(*operand, env);
                if (!part || total + part->width > 64)
                    return std::nullopt;
                bits = (bits << part->width) | part->bits;
                total += part->width;
            }
            return width && total == width ? std::optional<PureValue>{PureValue{bits, width}} : std::nullopt;
        }
        case EK::Replication: {
            const auto& replication = expr.as<slang::ast::ReplicationExpression>();
            const auto count = value(replication.count(), env);
            const auto part = value(replication.concat(), env);
            if (!count || !part || !width || count->bits > 64)
                return std::nullopt;
            uint64_t bits = 0;
            for (uint64_t i = 0; i < count->bits; ++i)
                bits = (bits << part->width) | part->bits;
            return PureValue{bits & pureMask(width), width};
        }
        case EK::ElementSelect: {
            const auto& select = expr.as<slang::ast::ElementSelectExpression>();
            const auto base = value(select.value(), env);
            const auto index = value(select.selector(), env);
            if (!base || !index || !select.value().type)
                return std::nullopt;
            const auto offset = bitOffset(*select.value().type, static_cast<int64_t>(index->bits));
            return offset ? std::optional<PureValue>{PureValue{(base->bits >> *offset) & 1, 1}} : std::nullopt;
        }
        case EK::RangeSelect: {
            // Reuse the lvalue range math on a value that is a plain
            // named variable; a select of a computed value is rare
            // in a conversion and fails closed.
            const auto target = lvalueOf(expr, env);
            return target ? readLValue(*target, env) : std::nullopt;
        }
        default:
            return std::nullopt;
        }
    }

    enum class Flow { Normal, Return, Break, Continue, Fail };

    Flow exec(const slang::ast::Statement& stmt, PureEnv& env) {
        using SK = slang::ast::StatementKind;
        if (!spend())
            return Flow::Fail;
        switch (stmt.kind) {
        case SK::Empty:
            return Flow::Normal;
        case SK::List:
            for (const auto* child : stmt.as<slang::ast::StatementList>().list)
                if (const Flow flow = exec(*child, env); flow != Flow::Normal)
                    return flow;
            return Flow::Normal;
        case SK::Block:
            return exec(stmt.as<slang::ast::BlockStatement>().body, env);
        case SK::ExpressionStatement:
            return value(stmt.as<slang::ast::ExpressionStatement>().expr, env) ? Flow::Normal : Flow::Fail;
        case SK::VariableDeclaration: {
            const auto& symbol = stmt.as<slang::ast::VariableDeclStatement>().symbol;
            if (!symbol.getType().isIntegral() || symbol.getType().getBitWidth() > 64)
                return Flow::Fail;
            const auto* initializer = symbol.getInitializer();
            // A static initializer runs once, not per call; the fresh
            // frame would not reproduce it.
            if (initializer && symbol.lifetime == slang::ast::VariableLifetime::Static)
                return Flow::Fail;
            if (!initializer) {
                env.vars[&symbol] = std::nullopt;
                return Flow::Normal;
            }
            const auto init = value(*initializer, env);
            if (!init)
                return Flow::Fail;
            const int width = static_cast<int>(symbol.getType().getBitWidth());
            env.vars[&symbol] =
                PureValue{pureExtend(*init, width, initializer->type && initializer->type->isSigned()), width};
            return Flow::Normal;
        }
        case SK::Return: {
            const auto& ret = stmt.as<slang::ast::ReturnStatement>();
            if (ret.expr) {
                const auto result = value(*ret.expr, env);
                if (!result)
                    return Flow::Fail;
                env.returned = result->bits;
            } else if (env.returnVar) {
                const auto it = env.vars.find(env.returnVar);
                if (it == env.vars.end() || !it->second)
                    return Flow::Fail;
                env.returned = it->second->bits;
            } else {
                return Flow::Fail;
            }
            return Flow::Return;
        }
        case SK::Conditional: {
            const auto& conditional = stmt.as<slang::ast::ConditionalStatement>();
            if (conditional.conditions.size() != 1 || conditional.conditions[0].pattern)
                return Flow::Fail;
            const auto cond = value(*conditional.conditions[0].expr, env);
            if (!cond)
                return Flow::Fail;
            if (cond->bits != 0)
                return exec(conditional.ifTrue, env);
            return conditional.ifFalse ? exec(*conditional.ifFalse, env) : Flow::Normal;
        }
        case SK::Case: {
            const auto& caseStmt = stmt.as<slang::ast::CaseStatement>();
            if (caseStmt.condition != slang::ast::CaseStatementCondition::Normal)
                return Flow::Fail;
            const auto selector = value(caseStmt.expr, env);
            if (!selector)
                return Flow::Fail;
            for (const auto& item : caseStmt.items) {
                for (const auto* itemExpr : item.expressions) {
                    const auto candidate = value(*itemExpr, env);
                    if (!candidate)
                        return Flow::Fail;
                    const int width = std::max(selector->width, candidate->width);
                    if (pureExtend(*selector, width, false) == pureExtend(*candidate, width, false))
                        return exec(*item.stmt, env);
                }
            }
            return caseStmt.defaultCase ? exec(*caseStmt.defaultCase, env) : Flow::Normal;
        }
        case SK::ForLoop: {
            const auto& loop = stmt.as<slang::ast::ForLoopStatement>();
            for (const auto* var : loop.loopVars) {
                if (!var->getType().isIntegral() || var->getType().getBitWidth() > 64)
                    return Flow::Fail;
                const auto* initializer = var->getInitializer();
                if (!initializer) {
                    env.vars[var] = std::nullopt;
                    continue;
                }
                const auto init = value(*initializer, env);
                if (!init)
                    return Flow::Fail;
                const int width = static_cast<int>(var->getType().getBitWidth());
                env.vars[var] = PureValue{pureExtend(*init, width, false), width};
            }
            for (const auto* initializer : loop.initializers)
                if (!value(*initializer, env))
                    return Flow::Fail;
            while (true) {
                if (!spend())
                    return Flow::Fail;
                if (loop.stopExpr) {
                    const auto stop = value(*loop.stopExpr, env);
                    if (!stop)
                        return Flow::Fail;
                    if (stop->bits == 0)
                        return Flow::Normal;
                }
                const Flow flow = exec(loop.body, env);
                if (flow == Flow::Break)
                    return Flow::Normal;
                if (flow != Flow::Normal && flow != Flow::Continue)
                    return flow;
                for (const auto* step : loop.steps)
                    if (!value(*step, env))
                        return Flow::Fail;
            }
        }
        case SK::WhileLoop: {
            const auto& loop = stmt.as<slang::ast::WhileLoopStatement>();
            while (true) {
                if (!spend())
                    return Flow::Fail;
                const auto cond = value(loop.cond, env);
                if (!cond)
                    return Flow::Fail;
                if (cond->bits == 0)
                    return Flow::Normal;
                const Flow flow = exec(loop.body, env);
                if (flow == Flow::Break)
                    return Flow::Normal;
                if (flow != Flow::Normal && flow != Flow::Continue)
                    return flow;
            }
        }
        case SK::DoWhileLoop: {
            const auto& loop = stmt.as<slang::ast::DoWhileLoopStatement>();
            while (true) {
                if (!spend())
                    return Flow::Fail;
                const Flow flow = exec(loop.body, env);
                if (flow == Flow::Break)
                    return Flow::Normal;
                if (flow != Flow::Normal && flow != Flow::Continue)
                    return flow;
                const auto cond = value(loop.cond, env);
                if (!cond)
                    return Flow::Fail;
                if (cond->bits == 0)
                    return Flow::Normal;
            }
        }
        case SK::RepeatLoop: {
            const auto& loop = stmt.as<slang::ast::RepeatLoopStatement>();
            const auto count = value(loop.count, env);
            if (!count || count->bits > 100000)
                return Flow::Fail;
            for (uint64_t i = 0; i < count->bits; ++i) {
                if (!spend())
                    return Flow::Fail;
                const Flow flow = exec(loop.body, env);
                if (flow == Flow::Break)
                    return Flow::Normal;
                if (flow != Flow::Normal && flow != Flow::Continue)
                    return flow;
            }
            return Flow::Normal;
        }
        case SK::Break:
            return Flow::Break;
        case SK::Continue:
            return Flow::Continue;
        default:
            return Flow::Fail;
        }
    }
};

// The conversion `convert` (a call or an expression over one operand)
// proven to change at most one bit per unit step, over every input of
// `width` bits including the wrap. Returns the code of 0, which the
// reset correspondence needs, or nullopt when evaluation fails or a
// step changes more than one bit. The width cap keeps the exhaustive
// check bounded; wider custom conversions remain unproven.
struct ProvenConversion {
    uint64_t code_at_zero;
    bool standard; // codes[i] == i ^ (i >> 1) for every i
};

template <typename Convert> static std::optional<ProvenConversion> proveOneBitConversion(int width, Convert&& convert) {
    if (width < 2 || width > 12)
        return std::nullopt;
    const uint64_t count = uint64_t{1} << width;
    std::vector<uint64_t> codes;
    codes.reserve(count);
    for (uint64_t input = 0; input < count; ++input) {
        const auto code = convert(input);
        if (!code)
            return std::nullopt;
        codes.push_back(*code & pureMask(width));
    }
    bool standard = true;
    for (uint64_t input = 0; input < count; ++input) {
        if (std::popcount(codes[input] ^ codes[(input + 1) % count]) > 1)
            return std::nullopt;
        standard = standard && codes[input] == (input ^ (input >> 1));
    }
    return ProvenConversion{codes[0], standard};
}

// FFNode::gray_counter for `reg`: the counter every write outside the
// asynchronous reset (which loads a constant) loads a proven one-bit
// code of, where b is the counter or a net or variable driven with
// `counter + step` (then `next` gets b, FFNode::gray_next). The code
// is either the standard `b ^ (b >> 1)` directly or through a net or
// variable one continuous assignment drives with it, or a conversion
// through a function call (`dec2gray(b)`, prim_fifo_async's reflected
// code included) or a concatenation (`{b[MSB], ^b}`, its depth-2
// form) that proveOneBitConversion checks over every input; then
// `code_at_zero` is the code of 0 for the reset correspondence --
// set only for a non-standard encoding, since a proven standard
// encoding takes the standard reset correspondence instead.
// Empty when the writes do not agree or no proof holds.
struct GrayConversion {
    std::string counter;
    std::string next;
    std::optional<uint64_t> code_at_zero;
};

static std::optional<GrayConversion> grayCounterOf(const ResetSplitWrites& writes, const std::string& var,
                                                   const slang::ast::VariableSymbol& reg,
                                                   const ContinuousDrivers& drivers) {
    using EK = slang::ast::ExpressionKind;
    slang::ast::EvalContext eval(reg);
    const int regWidth = static_cast<int>(reg.getType().getBitWidth());
    // b of b ^ (b >> 1) or (b >> 1) ^ b.
    auto grayOperand = [&](const slang::ast::Expression& expr) -> const slang::ast::Symbol* {
        const auto& e = withoutConversions(expr);
        if (e.kind != EK::BinaryOp || e.as<slang::ast::BinaryExpression>().op != slang::ast::BinaryOperator::BinaryXor)
            return nullptr;
        const auto& x = e.as<slang::ast::BinaryExpression>();
        auto halfOf = [&](const slang::ast::Expression& shifted,
                          const slang::ast::Expression& value) -> const slang::ast::Symbol* {
            const auto& sh = withoutConversions(shifted);
            if (sh.kind != EK::BinaryOp)
                return nullptr;
            const auto& shift = sh.as<slang::ast::BinaryExpression>();
            const auto amount = shift.right().eval(eval);
            const auto* b = namedSymbol(value);
            return shift.op == slang::ast::BinaryOperator::LogicalShiftRight && amount.isInteger() &&
                           amount.integer().as<int64_t>() == 1 && b && b == namedSymbol(shift.left())
                       ? b
                       : nullptr;
        };
        if (const auto* b = halfOf(x.right(), x.left()))
            return b;
        return halfOf(x.left(), x.right());
    };
    // The counter behind operand b: b itself, or the counter a
    // continuous assignment drives b with `counter + step`.
    auto counterBehind = [&](const slang::ast::Symbol* b) -> const slang::ast::Symbol* {
        const auto* driver = driverOf(*b, drivers);
        if (!driver)
            return b;
        return unitIncrementOf(*driver, eval);
    };
    struct WriteConversion {
        const slang::ast::Symbol* counter;
        const slang::ast::Symbol* operand;
        std::optional<uint64_t> code_at_zero;
    };
    auto conversionOf = [&](const slang::ast::Expression& writeValue) -> std::optional<WriteConversion> {
        const auto& value = withoutConversions(writeValue);
        // Standard form, directly or through a driven net/variable.
        const slang::ast::Symbol* b = grayOperand(value);
        const slang::ast::Expression* conversion = &value;
        if (!b) {
            if (const auto* gray = namedSymbol(value))
                if (const auto* driver = driverOf(*gray, drivers)) {
                    conversion = &withoutConversions(*driver);
                    b = grayOperand(*conversion);
                }
        }
        if (b) {
            const auto* counter = counterBehind(b);
            return counter ? std::optional<WriteConversion>{WriteConversion{counter, b, std::nullopt}} : std::nullopt;
        }
        if (regWidth == 1) {
            // A 1-bit code is a toggle: loading the counter or its
            // next-value net (through identity aliases, prim_fifo_async's
            // depth-1 gray_d = ptr_d) changes at most the one bit.
            const slang::ast::Expression* alias = conversion;
            const slang::ast::Symbol* operand = namedSymbol(*alias);
            for (int hop = 0; operand && hop < 4; ++hop) {
                const auto* driver = driverOf(*operand, drivers);
                if (!driver || !namedSymbol(*driver))
                    break;
                alias = &withoutConversions(*driver);
                operand = namedSymbol(*alias);
            }
            if (operand) {
                if (const auto* counter = counterBehind(operand))
                    return WriteConversion{counter, operand, std::nullopt};
                return std::nullopt;
            }
            if (const auto* incremented = unitIncrementOf(*conversion, eval))
                return WriteConversion{incremented, incremented, std::nullopt};
            return std::nullopt;
        }
        // Function-call or concatenation conversion, proven by
        // evaluation. The operand is the one signal the conversion
        // reads; for a call it is the single argument, which may also
        // be `counter + 1` written out (fixture 97).
        if (conversion->kind != EK::Call && conversion->kind != EK::Concatenation)
            return std::nullopt;
        if (!conversion->type || static_cast<int>(conversion->type->getBitWidth()) != regWidth)
            return std::nullopt;
        const slang::ast::Symbol* operand = nullptr;
        const slang::ast::Symbol* counter = nullptr;
        bool argumentIsNext = false;
        if (conversion->kind == EK::Call) {
            const auto& call = conversion->as<slang::ast::CallExpression>();
            if (call.isSystemCall() || call.arguments().size() != 1 || !call.arguments()[0])
                return std::nullopt;
            const auto* sub = std::get<0>(call.subroutine);
            if (!sub || sub->getArguments().size() != 1 ||
                static_cast<int>(sub->getArguments()[0]->getType().getBitWidth()) != regWidth)
                return std::nullopt;
            const auto& argument = withoutConversions(*call.arguments()[0]);
            if (!argument.type || static_cast<int>(argument.type->getBitWidth()) != regWidth)
                return std::nullopt;
            if (const auto* named = namedSymbol(argument)) {
                operand = named;
                counter = counterBehind(named);
            } else if (const auto* incremented = unitIncrementOf(argument, eval)) {
                // Only a constant step of 1: a variable step could move
                // the argument by two between updates.
                const auto& add = argument.as<slang::ast::BinaryExpression>();
                const auto step =
                    namedSymbol(add.left()) == incremented ? add.right().eval(eval) : add.left().eval(eval);
                if (!step.isInteger() || step.integer().as<int64_t>() != 1)
                    return std::nullopt;
                operand = incremented;
                counter = incremented;
                argumentIsNext = true;
            }
            if (!counter)
                return std::nullopt;
        } else {
            bool ambiguous = false;
            conversion->visit(slang::ast::makeVisitor([&](auto&, const slang::ast::ValueExpressionBase& ref) {
                const auto* signal = namedSignal(ref);
                if (signal->kind == slang::ast::SymbolKind::Parameter ||
                    signal->kind == slang::ast::SymbolKind::EnumValue)
                    return;
                if (operand && operand != signal)
                    ambiguous = true;
                operand = signal;
                if (!ref.type || static_cast<int>(ref.type->getBitWidth()) != regWidth)
                    ambiguous = true;
            }));
            if (ambiguous || !operand)
                return std::nullopt;
            counter = counterBehind(operand);
            if (!counter)
                return std::nullopt;
        }
        const auto proven = proveOneBitConversion(regWidth, [&](uint64_t input) -> std::optional<uint64_t> {
            PureEvaluator evaluator{eval};
            PureEnv env;
            // For `dec2gray(counter + 1)` the counter is one behind the
            // conversion input, so the code of 0 is still codes[0].
            env.vars[operand] = PureValue{argumentIsNext ? (input - 1) & pureMask(regWidth) : input, regWidth};
            const auto code = evaluator.value(*conversion, env);
            return code ? std::optional<uint64_t>{code->bits} : std::nullopt;
        });
        if (!proven)
            return std::nullopt;
        return WriteConversion{counter, operand,
                               proven->standard ? std::nullopt : std::optional<uint64_t>{proven->code_at_zero}};
    };
    for (const auto* write : writesOf(writes.resetOf, var)) {
        const auto value = writesWholeRegister(*write, reg) ? write->value->eval(eval) : slang::ConstantValue();
        if (!value.isInteger() || value.integer().hasUnknown())
            return std::nullopt;
    }
    std::optional<WriteConversion> agreed;
    for (const auto* write : writesOf(writes.runningOf, var)) {
        if (!writesWholeRegister(*write, reg))
            return std::nullopt;
        const auto conversion = conversionOf(*write->value);
        if (!conversion)
            return std::nullopt;
        if (agreed && (agreed->counter != conversion->counter || agreed->operand != conversion->operand ||
                       agreed->code_at_zero != conversion->code_at_zero))
            return std::nullopt;
        agreed = conversion;
    }
    if (!agreed)
        return std::nullopt;
    return GrayConversion{agreed->counter->getHierarchicalPath(),
                          agreed->counter == agreed->operand ? std::string{} : agreed->operand->getHierarchicalPath(),
                          agreed->code_at_zero};
}

// Forward declarations
static void processInstance(const slang::ast::InstanceSymbol& inst, const std::string& prefix,
                            const std::string& primitive_name, const std::vector<std::string>& ancestors,
                            ClockDatabase& clock_db, std::vector<std::unique_ptr<FFNode>>& ff_nodes,
                            std::vector<LatchWarning>& latch_warnings, std::vector<FFClassificationError>& errors);

static void processMembers(const slang::ast::Scope& scope, const std::string& inst_path, const std::string& module_path,
                           const std::string& primitive_name, const std::vector<std::string>& ancestors,
                           ClockDatabase& clock_db, std::vector<std::unique_ptr<FFNode>>& ff_nodes,
                           std::vector<LatchWarning>& latch_warnings, std::vector<FFClassificationError>& errors,
                           const ContinuousDrivers& drivers);

// Walk an instance and extract FFs from always_ff blocks
static void processInstance(const slang::ast::InstanceSymbol& inst, const std::string& prefix,
                            const std::string& primitive_name, const std::vector<std::string>& ancestors,
                            ClockDatabase& clock_db, std::vector<std::unique_ptr<FFNode>>& ff_nodes,
                            std::vector<LatchWarning>& latch_warnings, std::vector<FFClassificationError>& errors) {
    std::string inst_path = prefix.empty() ? instanceName(inst) : prefix + "." + instanceName(inst);

    processMembers(inst.body, inst_path, inst_path, primitive_name, ancestors, clock_db, ff_nodes, latch_warnings,
                   errors, continuousDrivers(inst.body));
}

// Walk members of any scope (InstanceBody, GenerateBlock, etc.)
static void processMembers(const slang::ast::Scope& scope, const std::string& inst_path, const std::string& module_path,
                           const std::string& primitive_name, const std::vector<std::string>& ancestors,
                           ClockDatabase& clock_db, std::vector<std::unique_ptr<FFNode>>& ff_nodes,
                           std::vector<LatchWarning>& latch_warnings, std::vector<FFClassificationError>& errors,
                           const ContinuousDrivers& drivers) {
    DynamicWriters dynamic(scope);
    // The scope's variables by name, for the flops' widths (the first of a
    // name, as a scan of the members finds it).
    std::unordered_map<std::string_view, const slang::ast::VariableSymbol*> variables;
    for (auto& sm : scope.members())
        if (sm.kind == slang::ast::SymbolKind::Variable)
            variables.emplace(sm.name, &sm.as<slang::ast::VariableSymbol>());
    // The variable that a block writes as `name`, if that is all of it.
    auto wholeVariable = [&](const std::string& name, const slang::ast::ValueSymbol* written,
                             const slang::ast::Expression& target) -> const slang::ast::VariableSymbol* {
        const bool by_path = namedByPath(target);
        // A generate block names a part of a variable of its module like the whole variable.
        const bool outer = written && !variables.contains(name) && slang::ast::ValueExpressionBase::isKind(target.kind);
        if (written && (by_path || outer || isBlockLocal(*written)))
            return name == (by_path ? written->getHierarchicalPath() : std::string(written->name))
                       ? written->as_if<slang::ast::VariableSymbol>()
                       : nullptr;
        const auto var = variables.find(name);
        return var == variables.end() ? nullptr : var->second;
    };

    for (auto& member : instanceMembers(scope)) {
        if (member.kind == slang::ast::SymbolKind::ProceduralBlock) {
            auto& block = member.as<slang::ast::ProceduralBlockSymbol>();

            // Flag latches as warnings (spec 4.2.3)
            if (block.procedureKind == slang::ast::ProceduralBlockKind::AlwaysLatch) {
                latch_warnings.push_back({inst_path,
                    "[Ac_conv03] always_latch detected — not a proper FF for CDC analysis"});
                continue;
            }

            if (block.procedureKind != slang::ast::ProceduralBlockKind::AlwaysFF &&
                block.procedureKind != slang::ast::ProceduralBlockKind::Always)
                continue;

            auto& body = block.getBody();

            // The body of always_ff is typically a TimedStatement
            const slang::ast::TimingControl* timing = nullptr;
            const slang::ast::Statement* inner_stmt = nullptr;

            if (body.kind == slang::ast::StatementKind::Timed) {
                auto& timed = body.as<slang::ast::TimedStatement>();
                timing = &timed.timing;
                inner_stmt = &calledBody(timed.stmt);
            }

            if (!timing) continue;

            // Extract clock and reset from sensitivity list
            auto events = extractEvents(*timing, scope);
            // shortcut: the other passes read a plain `always @(cb)` as combinational logic, so its flops are not
            // checked. Let levelSensitive() look into the clocking block to check them.
            if (block.procedureKind == slang::ast::ProceduralBlockKind::Always &&
                (levelSensitive(*timing) || !hasSequentialEdgeEvent(events)))
                continue;
            bool multi_clock = false;
            auto sens = classifyEvents(events, *inner_stmt, &multi_clock);

            // Two rising edges can put an unnamed reset before the clock.
            // A declaration with a non-reset branch must not reassign a clock.
            if (events.size() == 2 && inner_stmt && !clock_db.sgdc_reset_pins.empty() &&
                (multi_clock || clock_db.sgdc_reset_pins.contains(sens.clock_path))) {
                for (size_t i = 0; i < 2; ++i) {
                    const auto& reset = events[i];
                    const auto& clock = events[1 - i];
                    const auto pin = clock_db.sgdc_reset_pins.find(reset.signal_path);
                    if (pin == clock_db.sgdc_reset_pins.end() || clock_db.sgdc_reset_pins.contains(clock.signal_path))
                        continue;
                    const auto guard = asyncGuard(*timing, clock.signal_path, scope);
                    if (!guard || guard->asserted_level != pin->second.high)
                        continue;
                    const auto writes = splitAtReset(*inner_stmt, &*guard);
                    if (writes.reset.empty() || !std::ranges::all_of(writes.reset, [&](const AssignInfo& write) {
                            const auto* var =
                                wholeVariable(write.lhs_name, writtenVariable(*write.target), *write.target);
                            return var && hasConstantReset(writes, write.lhs_name, *var);
                        }))
                        continue;
                    sens = {};
                    sens.clock_name = clock.signal_name;
                    sens.clock_path = clock.signal_path;
                    sens.clock_edge = clock.is_posedge ? Edge::Posedge : Edge::Negedge;
                    multi_clock = false;
                    break;
                }
            }

            // With two unnamed edges the first posedge can be the reset.
            // Prefer a proven mux clock only when the other edge controls
            // the outer branch at its asserted level.
            if (events.size() == 2 && !multi_clock && sens.reset_name.empty() &&
                !ClockTreeAnalyzer::isClockName(sens.clock_name) && !clock_db.mux_events.contains(sens.clock_path)) {
                const auto& candidate = events[events[0].signal_path == sens.clock_path ? 1 : 0];
                if (clock_db.mux_events.contains(candidate.signal_path)) {
                    const auto guard = asyncGuard(*timing, candidate.signal_path, scope);
                    auto* body = inner_stmt;
                    while (const auto* block = body->as_if<slang::ast::BlockStatement>())
                        body = &block->body;
                    const auto* branch = body->as_if<slang::ast::ConditionalStatement>();
                    if (guard && branch && branch->conditions.size() == 1 && !branch->conditions[0].pattern &&
                        valueWhileReset(*branch->conditions[0].expr, *guard) == true) {
                        sens.clock_name = candidate.signal_name;
                        sens.clock_path = candidate.signal_path;
                        sens.clock_edge = candidate.is_posedge ? Edge::Posedge : Edge::Negedge;
                    }
                }
            }

            if (multi_clock) {
                std::string clock_names;
                for (auto& ev : events) {
                    if (ClockTreeAnalyzer::isClockName(ev.signal_name) &&
                        !ClockTreeAnalyzer::isResetName(ev.signal_name)) {
                        if (!clock_names.empty()) clock_names += ", ";
                        clock_names += ev.signal_name;
                    }
                }
                errors.push_back({inst_path,
                    "[Ac_cdc11] Multiple clock edges in sensitivity list: " + clock_names +
                    ". FF may have ambiguous clocking."});
            }

            // An event such as `posedge (clk & en)` computes a clock of its own, like an `assign` to a wire.
            const bool computed = sens.clock_name.empty() && !sens.clock_path.empty();
            if (computed)
                sens.clock_name = sens.clock_path.substr(scope.asSymbol().getHierarchicalPath().size() + 1);
            if (sens.clock_name.empty()) continue;

            // The elaborated declaration already accounts for generate scopes.
            // A same-named net in a parent instance can be a different clock.
            const auto path = sens.clock_path.empty() ? inst_path + "." + sens.clock_name : sens.clock_path;
            ClockSource* source = nullptr;
            const ClockNet* phase = nullptr;
            if (auto net = clock_db.net_by_path.find(path); net != clock_db.net_by_path.end()) {
                source = net->second->source;
                if (net->second->phase_origin)
                    phase = net->second;
            }

            // A generated clock can be registered after propagation. Only an
            // exact match at this pin overrides the propagated net.
            for (const auto& candidate : clock_db.sources) {
                if (candidate->origin_signal != path)
                    continue;
                if (candidate->type == ClockSource::Type::Generated) {
                    source = candidate.get();
                    phase = nullptr;
                    break;
                }
                if (!source)
                    source = candidate.get();
            }
            if (!source && inst_path.find('.') == std::string::npos &&
                sens.clock_path == inst_path + "." + sens.clock_name) {
                for (const auto& candidate : clock_db.sources) {
                    if (candidate->origin_signal == sens.clock_name) {
                        source = candidate.get();
                        break;
                    }
                }
            }
            if (!source) {
                auto src = std::make_unique<ClockSource>();
                src->id = "auto_ff_" + path;
                src->name = sens.clock_name;
                src->origin_signal = path;
                const auto gate = clock_db.gate_branches.find(path);
                src->is_unsafe_comb_clock = computed && (gate == clock_db.gate_branches.end() || !gate->second.gated);
                source = clock_db.addSource(std::move(src));
            }
            // Keep the AST event for reset guards. The clock path and edge
            // used by the FF graph must refer to the same physical input.
            const auto& clockPath = phase ? phase->phase_origin->hier_path : sens.clock_path;
            auto edge = sens.clock_edge;
            if (phase && phase->phase_inverted)
                edge = edge == Edge::Posedge ? Edge::Negedge : Edge::Posedge;
            auto* domain = clock_db.findOrCreateDomain(source, edge);

            // Create reset signal if present
            ResetSignal* reset_ptr = nullptr;
            if (!sens.reset_name.empty()) {
                auto reset = std::make_unique<ResetSignal>();
                reset->hier_path = sens.reset_by_path ? sens.reset_path : inst_path + "." + sens.reset_name;
                reset->declared_path = sens.reset_path;
                reset->is_async = sens.reset_is_async;
                reset->polarity = sens.reset_polarity;
                reset_ptr = reset.get();
                clock_db.resets.push_back(std::move(reset));
            }

            std::optional<AsyncReset> asyncReset;
            if (sens.reset_is_async && !sens.reset_path.empty())
                asyncReset = AsyncReset{sens.reset_path, sens.reset_polarity == ResetSignal::Polarity::ActiveHigh};

            // Collect variables assigned in this always_ff → these are FFs
            // Also collect per-variable fanin signals (RHS references)
            std::vector<std::string> assigned_vars;
            std::vector<FFAssignInfo> assign_infos;
            // Signals a condition on which cannot be stated as a level
            // sampled at the clock edge (CaptureWalk::stateable): the block's
            // blocking writes and its sensitivity-list events other than the
            // clock, recognized as a reset or not (an unrecognized name such
            // as por_n is still an asynchronous control).
            std::vector<std::string> unstated;
            const auto enables = eventEnables(events, sens.clock_path, block);
            BlockTemporaries temps;
            std::vector<AssignInfo> writes;
            std::optional<BlockVariables> variables;
            std::vector<SyncReset> sync_resets;
            StatementWrites statementWrites;
            if (inner_stmt) {
                collectAssignedVars(*inner_stmt, assign_infos, {});
                collectAssignments(*inner_stmt, writes);
                addOuterConditions(enables, events.size(), *inner_stmt, writes, assign_infos);
                const SliceWriters writers(scope, assign_infos);
                for (auto& info : assign_infos) {
                    const auto port = dynamic.suffix(*info.target);
                    const auto slice = writers.fixedSuffix(info.lhs_name, *info.target);
                    if (port.empty() && slice.empty())
                        continue;
                    info.lhs_name += port + slice;
                    if (port.empty() || port.starts_with("[*]"))
                        info.declared_path = registerPath(inst_path, info.lhs_name, *info.target);
                    else {
                        info.declared_path = dynamicWriterPath(*info.target);
                        if (!info.declared_path.empty())
                            info.declared_path += slice;
                    }
                }
                unstated = blockingWriteRoots(*inner_stmt);
                if (!unstated.empty()) {
                    std::vector<AssignInfo> all;
                    // The call itself tells which writes only it reads.
                    collectAssignments(body, all);
                    temps = blockTemporaries(all);
                }
                variables.emplace(*inner_stmt, temps);
                collectSyncResets(*inner_stmt, sync_resets);
            }
            // The assignments to each variable, in order; the variables in
            // the order of their first assignment.
            std::unordered_map<std::string_view, std::vector<const FFAssignInfo*>> infos_by_var;
            for (const auto& info : assign_infos) {
                auto& infos = infos_by_var[info.lhs_name];
                if (infos.empty())
                    assigned_vars.push_back(info.lhs_name);
                infos.push_back(&info);
            }
            // In `s <= {a, b}; if (c) s.x <= d;` two flops of this list are the same bits.
            std::unordered_set<std::string_view> overlapping;
            auto loads = [](const FFAssignInfo* info) { return !info->rhs_signals.empty(); };
            for (const auto& [name, infos] : infos_by_var)
                for (auto end = name.find('.'); end != name.npos; end = name.find('.', end + 1))
                    if (const auto whole = infos_by_var.find(name.substr(0, end));
                        whole != infos_by_var.end() && std::ranges::any_of(infos, loads) &&
                        std::ranges::any_of(whole->second, loads))
                        overlapping.insert({name, whole->first});
            // So are `q[2:1]` and `q[1]`, or `r[0].f` and the `r[i].f` of a loop that gets to 0.
            std::set<std::tuple<const slang::ast::ValueSymbol*, int64_t, int64_t, std::string_view>> slices;
            std::vector<std::string_view> loops;
            for (const auto& [name, infos] : infos_by_var)
                for (const auto* info : infos)
                    if (const auto bits = loads(info) ? writtenBits(*info->target) : std::nullopt) {
                        if (uint64_t(bits->second - bits->first) == info->target->type->getSelectableWidth())
                            slices.emplace(writtenVariable(*info->target), bits->first, bits->second, name);
                        else if (loops.empty() || loops.back() != name)
                            loops.push_back(name);
                    }
            for (const auto name : loops) {
                const auto& target = *infos_by_var[name].front()->target;
                const auto* variable = writtenVariable(target);
                if (const auto other = slices.lower_bound({variable, std::numeric_limits<int64_t>::min(), 0, {}});
                    other == slices.end() || std::get<0>(*other) != variable)
                    continue;
                BitIntervals rows;
                if (!CaptureWalk(std::string(name), target, true, nullptr, unstated, statementWrites, block, &rows)
                         .run(*inner_stmt))
                    rows = {{0, kAllBits}};
                for (const auto& [first, last] : rows)
                    slices.emplace(variable, first, last, name);
            }
            for (auto a = slices.begin(); a != slices.end(); ++a)
                for (auto b = std::next(a);
                     b != slices.end() && std::get<0>(*b) == std::get<0>(*a) && std::get<1>(*b) < std::get<2>(*a); ++b)
                    if (std::get<3>(*a) != std::get<3>(*b))
                        overlapping.insert({std::get<3>(*a), std::get<3>(*b)});
            for (const auto& ev : events)
                if (!ev.signal_path.empty() && ev.signal_path != sens.clock_path)
                    unstated.push_back(ev.signal_path);

            if (assigned_vars.empty()) {
                // Fallback: create a single FF node for the entire block.
                // The body WAS walked but every LHS extraction produced
                // an empty name (e.g., bit-selects on packed structs not
                // yet supported, or all assignments were to parameters
                // and got filtered). Mark fanin_populated=true so
                // findNextFF treats this as "walked but no inputs"
                // (suspicious -> reject) rather than "library-cell stub
                // never walked" (accept). The library-cell stub path
                // creates FFs from Instance kind (lines ~400+), not from
                // ProceduralBlock kind, so it's a separate path and
                // remains fanin_populated=false.
                auto ff = std::make_unique<FFNode>();
                ff->hier_path = inst_path + ".__always_ff_" +
                    std::to_string(ff_nodes.size());
                ff->domain = domain;
                ff->clock_path = clockPath;
                ff->reset = reset_ptr;
                ff->primitive_name = primitive_name;
                ff->ancestor_primitives = ancestors;
                ff->module_path = module_path;
                ff->fanin_populated = true;
                ff->location = block.location;
                ff->block = &block;
                ff_nodes.push_back(std::move(ff));
            } else {
                std::optional<ResetSplitWrites> blockWrites; // split once per block, on first use
                const bool checkGuard = !reset_ptr || clock_db.sgdc_reset_pins.contains(sens.reset_path);
                const auto guard = checkGuard && !multi_clock && inner_stmt && events.size() == 2
                                       ? asyncGuard(*timing, sens.clock_path, scope)
                                       : std::nullopt;
                std::optional<ResetSplitWrites> guardWrites;
                if (guard)
                    guardWrites = splitAtReset(*inner_stmt, &*guard);
                for (auto& var_name : assigned_vars) {
                    auto ff = std::make_unique<FFNode>();
                    const auto& target = *infos_by_var[var_name].front()->target;
                    ff->hier_path = registerPath(inst_path, var_name, target);
                    ff->domain = domain;
                    ff->clock_path = clockPath;
                    ff->reset = reset_ptr;
                    ff->primitive_name = primitive_name;
                    ff->ancestor_primitives = ancestors;
                    ff->module_path = module_path;
                    ff->location = block.location;
                    ff->variable = writtenVariable(target);
                    ff->block = &block;
                    for (const auto* info : infos_by_var[var_name]) {
                        ff->targets.push_back(info->target);
                        if (writtenVariable(*info->target) != ff->variable)
                            ff->variable = nullptr; // a local variable has the same name
                    }
                    ff->temporary = ff->variable && std::ranges::find(temps.known, ff->variable) != temps.known.end();
                    ff->overlaps = overlapping.contains(var_name);

                    // Record the bit width of the variable. Width feeds the
                    // wide-bus-CDC rule (Ac_cdc04) in sync_verifier.
                    const auto* varSymbol = wholeVariable(var_name, ff->variable, target);
                    if (varSymbol) {
                        ff->location = varSymbol->location;
                        ff->declared_path = varSymbol->getHierarchicalPath();
                        auto& type = varSymbol->getType();
                        if (type.isIntegral()) {
                            ff->width = static_cast<int>(type.getBitWidth());
                        } else if (type.isUnpackedStruct() && type.isFixedSize()) {
                            ff->width = static_cast<int>(type.getSelectableWidth());
                        } else if (type.isUnpackedArray() && type.hasFixedRange() &&
                                   type.getArrayElementType()->isFixedSize()) {
                            const auto bits = type.getSelectableWidth();
                            if (bits <= std::numeric_limits<int>::max())
                                ff->storage_bits = static_cast<int>(bits);
                            ff->storage_depth = static_cast<int>(type.getFixedRange().width());
                        }
                    }
                    if (guardWrites && varSymbol && hasConstantReset(*guardWrites, var_name, *varSymbol))
                        ff->async_guard = {guard->path, guard->asserted_level};
                    const bool declaredGuard = !asyncReset && guardWrites && clock_db.declaredReset(*ff);
                    const auto& var_infos = infos_by_var[var_name];
                    if (var_infos.size() == 1)
                        ff->selected_copy = var_infos.front()->selected_copy;
                    if (ff->storage_depth == 0) {
                        // A memory written from a generate scope has no
                        // varSymbol above; the write target still names
                        // the array type (storage[0] of a depth-1 FIFO).
                        for (const auto* ai : var_infos) {
                            const slang::ast::Type* arrayType = nullptr;
                            if (ai->target->kind == slang::ast::ExpressionKind::ElementSelect)
                                arrayType = ai->target->as<slang::ast::ElementSelectExpression>().value().type;
                            else if (ai->target->type && ai->target->type->isUnpackedArray())
                                arrayType = ai->target->type;
                            if (arrayType && arrayType->isUnpackedArray() && arrayType->hasFixedRange() &&
                                arrayType->getArrayElementType()->isIntegral()) {
                                ff->storage_depth = static_cast<int>(arrayType->getFixedRange().width());
                                break;
                            }
                        }
                    }
                    if (ff->declared_path.empty()) {
                        int64_t width = 0;
                        for (const auto* ai : var_infos)
                            ff->parts = uniteBits(std::move(ff->parts), writtenParts(*ai->target));
                        for (const auto& [first, last] : ff->parts)
                            width += last - first;
                        if (ff->variable && !inField(target) &&
                            static_cast<uint64_t>(width) == ff->variable->getType().getSelectableWidth())
                            ff->parts.clear(); // a generate block writes all of it
                        if (width <= std::numeric_limits<int>::max())
                            ff->width = static_cast<int>(width);
                        for (const auto* ai : var_infos) {
                            if (ai->target->type->isFixedSize())
                                ff->width =
                                    std::max(ff->width, static_cast<int>(ai->target->type->getSelectableWidth()));
                            // The reset of a memory port can clear other entries than the address names.
                            if (ff->declared_path.empty())
                                ff->declared_path = ai->declared_path;
                        }
                    }

                    // A writer such as mem[addr][3:0] can retain the full
                    // array coordinates without naming the array as a whole.
                    if (!ff->storage_bits && ff->parts.empty() && ff->variable && ff->width > 0) {
                        const auto& type = ff->variable->getType();
                        if (type.isUnpackedArray() && type.hasFixedRange() &&
                            type.getArrayElementType()->isIntegral() &&
                            type.getSelectableWidth() == uint64_t(ff->width) &&
                            std::ranges::any_of(ff->targets, dynamicRow)) {
                            ff->storage_bits = ff->width;
                            ff->storage_depth = static_cast<int>(type.getFixedRange().width());
                        }
                    }

                    // Populate fanin_signals from all assignments to this variable
                    ff->fanin_signals = inputNames(var_infos, ff->variable);
                    for (const auto* ai : var_infos) {
                        for (const auto& guard : ai->guard_signals) {
                            if (std::find(ff->capture_conditions.begin(), ff->capture_conditions.end(), guard) ==
                                ff->capture_conditions.end())
                                ff->capture_conditions.push_back(guard);
                        }
                    }
                    ff->own_inputs = std::ranges::count_if(ff->fanin_signals, [&](const auto& name) {
                        return name == var_name || name.starts_with(var_name + ".");
                    });
                    std::vector<const slang::ast::Expression*> load_conditions;
                    for (const auto* ai : var_infos) {
                        if (ai->rhs_signals.empty() || ai->hold)
                            continue;
                        ff->load_gates.push_back(ai->gates);
                        load_conditions.insert(load_conditions.end(), ai->conditions.begin(), ai->conditions.end());
                    }
                    if (variables)
                        variables->addReads(load_conditions, ff->load_condition_reads, ff->load_condition_bits);
                    std::erase(ff->load_condition_reads, ff->async_guard.path);
                    if (variables && !sync_resets.empty())
                        ff->sync_resets = clearingResets(sync_resets, var_infos, load_conditions, *variables);
                    // Mark that the always_ff body was walked. If
                    // fanin_signals is empty AFTER this walk, the FF
                    // genuinely has no runtime data inputs (e.g., its
                    // only assignment is to a parameter which was
                    // filtered) -- distinct from "fanin not collected
                    // because we didn't walk the body".
                    ff->fanin_populated = true;

                    // The path of the flop if each write sets all of it. A generate block can write an element of a
                    // variable of its module by the name of the variable.
                    auto whole = eventSignalPath(target);
                    if ((varSymbol && whole != ff->declared_path) ||
                        std::ranges::any_of(ff->targets,
                                            [&](const auto* part) { return eventSignalPath(*part) != whole; }))
                        whole.clear();

                    // Synchronizer stage shape: every bit written every clock
                    // outside an asynchronous reset, the last write to each a
                    // copy or a constant, and every bit copied on some pass (a
                    // bit only ever set to a constant is a tie-off, not a
                    // stage): a plain copy (plain_capture), or a
                    // shift-register synchronizer with fanin {self, input}.
                    auto shapeIn = [&](const slang::ast::Statement& body) {
                        return captureShape(body, var_name, target, ff->width, !whole.empty(),
                                            asyncReset      ? &*asyncReset
                                            : declaredGuard ? &*guard
                                                            : nullptr,
                                            block, unstated, statementWrites);
                    };
                    const auto shape = inner_stmt ? shapeIn(*inner_stmt) : CaptureShape{};
                    const bool gated = !enables.clock.empty();
                    ff->plain_capture = shape.plain && !gated;
                    ff->copy_conditions = gated ? std::vector<std::vector<SignalLevel>>{} : shape.copy_conditions;
                    if (const auto filled = temps.if_filled.find(ff->variable); filled != temps.if_filled.end())
                        ff->temporary |= filled->second ? shapeIn(*filled->second).every_clock : shape.every_clock;
                    if (varSymbol && ff->width >= 2) {
                        const bool vectorShift =
                            ff->fanin_signals.size() == 2 &&
                            std::ranges::find(ff->fanin_signals, var_name) != ff->fanin_signals.end();
                        const bool fieldShift = varSymbol->getType().isStruct() &&
                                                ff->fanin_signals.size() == static_cast<size_t>(ff->width) &&
                                                std::ranges::count_if(ff->fanin_signals, [&](const auto& name) {
                                                    return !name.starts_with(var_name + ".");
                                                }) == 1;
                        if (vectorShift || fieldShift) {
                            int packedStages = 0;
                            if (vectorShift && inner_stmt && shape.every_clock) {
                                if (!blockWrites)
                                    blockWrites = splitAtReset(*inner_stmt, asyncReset ? &*asyncReset : nullptr);
                                packedStages = packedShiftDepth(*blockWrites, var_name);
                            }
                            classifyShift(*ff, *varSymbol, scope, shape.every_clock, packedStages);
                        }
                    }
                    if (inner_stmt && !whole.empty() && ff->width == 1 &&
                        (ff->plain_capture || ff->fanin_signals.empty())) {
                        if (asyncReset && !blockWrites)
                            blockWrites = splitAtReset(*inner_stmt, &*asyncReset);
                        if (asyncReset || !ff->async_guard.path.empty())
                            ff->reset_stage =
                                resetStage(asyncReset ? *blockWrites : *guardWrites, var_name, ff->plain_capture);
                        if (ff->reset_stage && ff->declared_path.empty())
                            ff->reset_stage->lane = whole;
                    }
                    // A twisted ring reads only itself, a gray conversion only its binary
                    // value or net, a counter itself and its step or its next-value net.
                    if (inner_stmt && varSymbol && !ff->fanin_signals.empty() && ff->fanin_signals.size() <= 2) {
                        if (!blockWrites)
                            blockWrites = splitAtReset(*inner_stmt, asyncReset ? &*asyncReset : nullptr);
                        const auto& functional = declaredGuard ? *guardWrites : *blockWrites;
                        const bool scalarLogic = ff->width == 1 && !shape.plain && ff->fanin_signals.size() == 2;
                        const bool copy =
                            (shape.plain || (shape.every_clock && ff->width > 1)) && ff->fanin_signals.size() == 1;
                        const bool scalar = varSymbol->getType().isScalar() && ff->fanin_signals.size() == 1 &&
                                            shape.every_clock && !ff->reset && ff->async_guard.path.empty();
                        if ((copy || scalarLogic || scalar) && !multi_clock) {
                            const auto* event = timing->as_if<slang::ast::SignalEventControl>();
                            const bool clocked =
                                event ? !event->iffCondition && (event->edge == slang::ast::EdgeKind::PosEdge ||
                                                                 event->edge == slang::ast::EdgeKind::NegEdge)
                                      : guard && !ff->async_guard.path.empty();
                            const auto& loads = writesOf(functional.runningOf, var_name);
                            if (clocked && loads.size() == 1 && writesWholeRegister(*loads.front(), *varSymbol)) {
                                const auto* a = loads.front()->assignment;
                                const bool direct = a && a->isNonBlocking() && !a->timingControl && !a->isCompound() &&
                                                    !loads.front()->in_loop && loads.front()->guards.empty() &&
                                                    updateGuard(functional, var_name) == "";
                                ff->nonblocking_copy = shape.plain && direct;
                                ff->unconditional_logic_load = scalarLogic && direct;
                                ff->scalar_load = scalar && direct;
                                if (copy && !shape.plain && direct && varSymbol->getType().isSimpleBitVector() &&
                                    functional.runningBody &&
                                    containsDirectWrite(*functional.runningBody, loads.front()->target) &&
                                    std::ranges::all_of(writesOf(functional.resetOf, var_name),
                                                        [](const auto* w) { return w->rhs_signals.empty(); }))
                                    recordInputSlices(*ff, a->right());
                            }
                        }
                        if (ff->fanin_signals.size() == 1) {
                            ff->twisted_ring =
                                ff->fanin_signals[0] == var_name && isTwistedRing(functional, var_name, *varSymbol);
                            if (!ff->twisted_ring)
                                if (const auto gray = grayCounterOf(functional, var_name, *varSymbol, drivers)) {
                                    ff->gray_counter = gray->counter;
                                    ff->gray_next = gray->next;
                                    ff->gray_code_at_zero = gray->code_at_zero;
                                }
                        }
                        if (!shape.plain && shape.every_clock && ff->width > 2 && clock_db.declaredReset(*ff))
                            ff->masked_copy = maskedCopyInput(functional, var_name, *varSymbol, unstated);
                        ff->unit_counter = isUnitCounter(functional, var_name, *varSymbol, drivers);
                        if (ff->unit_counter)
                            ff->counter_next = counterNextOf(functional, var_name);
                        if (ff->unit_counter || !ff->gray_counter.empty()) {
                            ff->update_guard = updateGuard(functional, var_name);
                            ff->reset_value = resetValueOf(functional, var_name, *varSymbol);
                        }
                    }

                    if (inner_stmt && (ff->unit_counter || ff->storage_depth > 1)) {
                        if (!blockWrites)
                            blockWrites = splitAtReset(*inner_stmt, asyncReset ? &*asyncReset : nullptr);
                        recordWriteEnable(*ff, *blockWrites, var_name);
                    }
                    ff_nodes.push_back(std::move(ff));
                }
            }
        }

        // Library cell FF recognition: check instance definition name for FF patterns
        if (member.kind == slang::ast::SymbolKind::Instance) {
            auto& child_inst = member.as<slang::ast::InstanceSymbol>();
            auto& def = child_inst.getDefinition();
            std::string def_name(def.name);
            std::string def_lower = def_name;
            std::transform(def_lower.begin(), def_lower.end(),
                           def_lower.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

            bool is_lib_ff = false;
            // Use alpha-boundary matching to avoid false positives
            // e.g., "fd" should match "FD1", "FDRE" but not "FIFO_DATA"
            for (auto& pat : {"dff", "sdff", "dffr", "fdre", "fdce", "fdrse"}) {
                size_t plen = std::strlen(pat);
                auto pos = def_lower.find(pat);
                while (pos != std::string::npos) {
                    bool start_ok = (pos == 0 || !std::isalpha(static_cast<unsigned char>(def_lower[pos - 1])));
                    size_t end = pos + plen;
                    bool end_ok = (end == def_lower.size() || !std::isalpha(static_cast<unsigned char>(def_lower[end])));
                    if (start_ok && end_ok) { is_lib_ff = true; break; }
                    pos = def_lower.find(pat, pos + 1);
                }
                if (is_lib_ff) break;
            }

            // Also check for (* cdc_ff *) attribute
            if (!is_lib_ff) {
                auto attrs = child_inst.getParentScope()->getCompilation().getAttributes(child_inst);
                for (auto* attr : attrs) {
                    if (attr->name == "cdc_ff") {
                        is_lib_ff = true;
                        break;
                    }
                }
            }

            // RTL can have such a name as well. Only a module with nothing to visit is a cell.
            const bool has_body = std::ranges::any_of(child_inst.body.members(), [](const slang::ast::Symbol& inner) {
                using enum slang::ast::SymbolKind;
                return inner.kind == ProceduralBlock || inner.kind == Instance || inner.kind == InstanceArray ||
                       inner.kind == GenerateBlock || inner.kind == GenerateBlockArray;
            });
            if (is_lib_ff && !has_body) {
                std::string child_path = inst_path + "." + instanceName(child_inst);
                // Try to find clock domain from port connections
                ClockDomain* domain = nullptr;
                for (auto* conn : child_inst.getPortConnections()) {
                    if (!conn) continue;
                    std::string port_name(conn->port.name);
                    std::string lower_port = port_name;
                    std::transform(lower_port.begin(), lower_port.end(),
                                   lower_port.begin(),
                        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (ClockTreeAnalyzer::isClockName(lower_port)) {
                        auto* expr = conn->getExpression();
                        if (expr) {
                            std::string clk_sig = extractSignalName(*expr);
                            if (!clk_sig.empty()) {
                                for (auto& src : clock_db.sources) {
                                    if (src->origin_signal == clk_sig) {
                                        domain = clock_db.findOrCreateDomain(
                                            src.get(), Edge::Posedge);
                                        break;
                                    }
                                }
                            }
                        }
                        break;
                    }
                }

                auto ff = std::make_unique<FFNode>();
                ff->hier_path = child_path;
                ff->domain = domain;
                ff->primitive_name = def_name;
                ff->ancestor_primitives.reserve(ancestors.size() + 1);
                ff->ancestor_primitives.push_back(primitive_name);
                ff->ancestor_primitives.insert(ff->ancestor_primitives.end(), ancestors.begin(), ancestors.end());
                ff->module_path = child_path;
                ff->location = child_inst.location;
                ff->plain_capture = true; // a flip-flop cell: D to Q, no logic svlens can see
                ff_nodes.push_back(std::move(ff));
            } else {
                // Recurse into child instances (non-library cells)
                std::vector<std::string> child_ancestors;
                child_ancestors.reserve(ancestors.size() + 1);
                child_ancestors.push_back(primitive_name);
                child_ancestors.insert(child_ancestors.end(), ancestors.begin(), ancestors.end());
                processInstance(child_inst, inst_path, def_name, child_ancestors, clock_db, ff_nodes, latch_warnings,
                                errors);
            }
        }

        // Recurse into generate blocks
        if (member.kind == slang::ast::SymbolKind::GenerateBlock) {
            auto& gen = member.as<slang::ast::GenerateBlockSymbol>();
            if (!gen.isUninstantiated) {
                std::string gen_name = gen.getExternalName();
                std::string gen_path = inst_path;
                if (!gen_name.empty())
                    gen_path = inst_path + "." + gen_name;
                processMembers(gen, gen_path, module_path, primitive_name, ancestors, clock_db, ff_nodes,
                               latch_warnings, errors, drivers);
            }
        }

        if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            auto& arr = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (auto* entry : arr.entries) {
                if (entry && !entry->isUninstantiated) {
                    std::string entry_path = inst_path + "." + generateBlockName(*entry);
                    processMembers(*entry, entry_path, module_path, primitive_name, ancestors, clock_db, ff_nodes,
                                   latch_warnings, errors, drivers);
                }
            }
        }
    }
}

void FFClassifier::analyze() {
    // Only the elaborated hierarchy: root.members() also holds the
    // placeholder instances slang builds for modules nothing instantiates
    // (under --top, the other modules of the same file), whose flops are
    // not in the design.
    for (const auto* inst : compilation_.getRoot().topInstances) {
        if (!inst)
            continue;
        processInstance(*inst, "", std::string(inst->getDefinition().name), {}, clock_db_, ff_nodes_, latch_warnings_,
                        errors_);
    }
    OtherReads reads;
    for (const auto& ff : ff_nodes_)
        if (ff->temporary) {
            reads.temporaries.emplace(ff->block, ff->variable);
            reads.callers.insert(ff->block);
        }
    if (reads.temporaries.empty())
        return;
    for (const auto* inst : compilation_.getRoot().topInstances)
        if (inst)
            inst->visit(reads);
    std::erase_if(reads.temporaries, [&](const auto& temporary) { return reads.found.contains(temporary.second); });
    temporaries_ = std::move(reads.temporaries);
    std::erase_if(ff_nodes_, [&](const auto& ff) { return temporaries_.contains({ff->block, ff->variable}); });
}

struct ShiftStages {
    int64_t lowest = 0, word = 1; // how many bits of a flat vector move together, counted from the lowest index
    std::vector<int64_t> order;   // from the first to the last
    int step = 0;                 // see FFNode::shift_step
    std::vector<int> bits;        // see FFNode::shift_order
    bool enabled = false;         // a clock edge can move nothing
    // As in `s = {s[0], d}; q <= s[1];`, where q stands in for the last of two stages.
    bool passed_on = false;
    ShiftRegisterReads::Blocks writtenBy;      // the stages each block writes
    std::unordered_map<Bit, int64_t> elements; // the stage of each register bit

    int64_t stageOf(int64_t element) const { return element - (element - lowest) % word; }
};

template <typename F> static bool anyLeaf(const BitGraph& g, Bit root, F&& matches) {
    std::vector<Bit> stack{root};
    std::unordered_set<Bit> seen;
    while (!stack.empty()) {
        const Bit x = stack.back() & ~Bit(1);
        stack.pop_back();
        if (!seen.insert(x).second)
            continue;
        if (const auto n = g.node(x); BitGraph::isLeaf(n)) {
            if (matches(x))
                return true;
        } else if (n.kind != BitGraph::Kind::Constant) {
            stack.insert(stack.end(), {n.a, n.b, n.c});
        }
    }
    return false;
}

// The stages of `reg` when every clock moves each value on by one stage and the first one
// copies or inverts an input or another register. A stage is an element of `reg`, or `word` of
// them if it is a flat vector, or, with `lanes`, the same element of each of its elements.
// One condition may set or clear all stages of a bit, and others may hold them, but none that
// reads another clock or an earlier stage, which would reach the last stage at once. Empty for
// any other register.
static ShiftStages shiftStages(BitModel& model, const slang::ast::ValueSymbol& reg, bool lanes, uint32_t word) {
    struct Place {
        int64_t element;
        uint32_t offset;
    };
    using Kind = BitGraph::Kind;
    const auto& g = model.graph;
    const auto value = model.value(reg);
    ShiftStages result;
    if (word > 1) {
        result.lowest = reg.getType().getFixedRange().lower();
        result.word = word;
    }
    std::map<int64_t, uint32_t> start; // the lowest bit of each stage
    std::unordered_map<Bit, Place> stages;
    std::map<uint32_t, std::vector<Bit>> chains; // the same bit of each stage
    std::vector<Bit> outside;
    const bool fields = reg.getType().isIntegral() && reg.getType().isStruct(); // each bit is a stage
    for (uint32_t i = 0; i < value.size(); ++i) {
        auto select = fields ? "[" + std::to_string(i) + "]" : BitModel::selectOf(reg, i);
        if (lanes && select.starts_with('['))
            select.erase(0, select.find('[', 1));
        if (!select.starts_with('['))
            return {};
        const int64_t element = result.stageOf(std::stoll(select.substr(1)));
        const auto offset = i - start.try_emplace(element, i).first->second;
        if (g.node(value[i]).kind != Kind::Register || g.leafOf(value[i]).symbol != &reg)
            outside.push_back(value[i]);
        else if (const auto& clocking = model.clocking(value[i]); !clocking.problem) {
            stages.emplace(value[i], Place{element, offset});
            chains[offset].push_back(value[i]);
            result.writtenBy[clocking.block].insert(element);
        } else
            return {};
    }
    // An element that nothing drives is unused. Any other unknown one can be a stage, or read one.
    auto mayBeStage = [&](Bit leaf) {
        return stages.contains(leaf) ||
               (g.node(leaf).kind == Kind::Opaque && g.leafOf(leaf).what != std::string_view(BitModel::Undriven));
    };
    if (stages.empty() || std::ranges::any_of(outside, [&](Bit bit) { return anyLeaf(g, bit, mayBeStage); }))
        return {};
    auto sameClock = [&](Bit a, Bit b) {
        const auto &x = model.clocking(a), &y = model.clocking(b);
        return x.edge == y.edge && x.gate == y.gate;
    };
    struct Reads {
        std::set<Bit> clocks; // of the registers, or 0 for what is not known
        std::set<int64_t> elements;
    };
    std::map<Bit, Reads> reads;
    auto isUnsafe = [&](Bit condition, const std::vector<Bit>& chain, int64_t last) {
        const bool added = !reads.contains(condition);
        auto& read = reads[condition];
        if (added)
            anyLeaf(g, condition, [&](Bit leaf) {
                if (const auto stage = stages.find(leaf); stage != stages.end())
                    read.elements.insert(stage->second.element);
                if (const auto kind = g.node(leaf).kind; kind != Kind::Input)
                    read.clocks.insert(kind == Kind::Register ? model.clocking(leaf).edge : BitGraph::False);
                return false;
            });
        return std::ranges::any_of(read.elements, [&](int64_t element) { return element != last; }) ||
               std::ranges::any_of(read.clocks, [&](Bit clock) {
                   return std::ranges::any_of(chain, [&](Bit stage) { return model.clocking(stage).edge != clock; });
               });
    };
    // What a bit takes while `gate` is true, which has to be a constant otherwise, and no enable holds it.
    auto taken = [&](Bit bit, Bit gate, std::set<Bit>& enables) -> std::optional<Bit> {
        Bit next = model.ungated(bit);
        if (gate != BitGraph::True) {
            const auto n = g.node(next);
            if (n.kind != Kind::And || (n.a != gate && n.b != gate))
                return std::nullopt;
            next = (n.a == gate ? n.b : n.a) ^ (next & 1);
        }
        for (auto n = g.node(next); n.kind == Kind::Mux; n = g.node(next)) {
            const Bit high = n.b ^ (next & 1), low = n.c ^ (next & 1);
            if (high != bit && low != bit)
                return std::nullopt;
            next = high == bit ? low : high;
            enables.insert(n.a);
        }
        return next;
    };
    auto orderUnder = [&](const std::vector<Bit>& chain, Bit gate) -> std::vector<int64_t> {
        std::map<int64_t, std::optional<int64_t>> from; // the element that each element takes
        std::set<Bit> enables;
        for (const Bit bit : chain) {
            const auto place = stages.at(bit);
            const auto value = taken(bit, gate, enables);
            if (!value)
                return {};
            std::optional<int64_t> source;
            if (const auto it = stages.find(*value); it == stages.end()) {
                if (const auto kind = g.node(*value).kind; kind != Kind::Register && kind != Kind::Input)
                    return {};
            } else if (it->second.offset == place.offset && sameClock(bit, *value)) {
                source = it->second.element;
            } else {
                return {};
            }
            from.emplace(place.element, source);
        }
        std::vector<int64_t> order;
        std::map<int64_t, int64_t> next;
        for (const auto& [element, source] : from)
            if (!source)
                order.push_back(element);
            else if (!next.emplace(*source, element).second)
                return {};
        if (order.size() != 1)
            return {};
        for (auto it = next.find(order[0]); it != next.end(); it = next.find(order.back()))
            order.push_back(it->second);
        auto unsafe = [&](Bit condition) { return isUnsafe(condition, chain, order.back()); };
        if (unsafe(gate) || std::ranges::any_of(enables, unsafe))
            return {};
        result.enabled |= !enables.empty();
        return order; // the others only keep or rotate values of their own
    };
    for (const auto& [offset, chain] : chains) {
        std::vector<Bit> gates{BitGraph::True};
        if (const auto& n = g.node(model.ungated(chain[0])); n.kind == Kind::And)
            gates.insert(gates.end(), {n.a, n.b});
        std::vector<int64_t> order;
        for (const Bit gate : gates)
            if (order.empty())
                order = orderUnder(chain, gate);
        if (order.empty() || (!result.order.empty() && order != result.order))
            return {};
        result.order = std::move(order);
    }
    for (const auto& [bit, place] : stages)
        result.elements.emplace(bit, place.element);
    for (size_t i = 1; i < result.order.size(); ++i) {
        const int step = static_cast<int>(start[result.order[i]]) - static_cast<int>(start[result.order[i - 1]]);
        result.step = i == 1 || step == result.step ? step : 0;
    }
    if (stages.size() == result.order.size())
        for (const auto element : result.order)
            result.bits.push_back(static_cast<int>(start[element]));
    return result;
}

// Adds what the other registers of the blocks that write `reg` take from its stages. The model
// knows the order of the statements there.
static void addBlockReads(BitModel& model, const slang::ast::ValueSymbol& reg, ShiftStages& stages,
                          const FFClassifier::BlockVariables& temporaries, RegisterReads& reads) {
    using namespace slang::ast;
    using Kind = BitGraph::Kind;
    const auto& g = model.graph;
    std::unordered_map<const ValueSymbol*, bool> targets; // whether they keep what the block writes
    for (const auto& [block, written] : stages.writtenBy) {
        std::vector<AssignInfo> writes;
        collectAssignments(block->getBody(), writes);
        for (const auto& write : writes) {
            const auto* target = writtenVariable(*write.target);
            targets[target] |= !temporaries.contains({block, target});
        }
    }
    auto isUnknown = [&](Bit leaf) {
        return g.node(leaf).kind == Kind::Opaque && g.leafOf(leaf).what != std::string_view(BitModel::Undriven);
    };
    std::unordered_set<Bit> followed;
    std::function<void(Bit)> take = [&](Bit root) {
        anyLeaf(g, root, [&](Bit leaf) {
            if (const auto stage = stages.elements.find(leaf); stage != stages.elements.end()) {
                reads.bits.insert(stage->second);
            } else if (isUnknown(leaf) && followed.insert(leaf).second) {
                const auto* symbol = g.leafOf(leaf).symbol;
                if (const auto* inputs = model.reads(leaf))
                    std::ranges::for_each(*inputs, take);
                else // what drives a signal elsewhere is not in these blocks
                    reads.whole |= !symbol || targets.contains(symbol);
            }
            return false;
        });
    };
    std::map<Bit, int> takers; // the registers that take what the last of two stages takes
    if (stages.order.size() == 2)
        for (const auto& [bit, element] : stages.elements)
            if (element == stages.order.back())
                takers.emplace(model.ungated(bit), 0);
    for (const auto& [target, kept] : targets) {
        const auto* variable = target ? target->as_if<VariableSymbol>() : nullptr;
        if (!kept || target == &reg || (variable && variable->lifetime == VariableLifetime::Automatic))
            continue;
        const auto word = target ? model.value(*target) : Word();
        reads.whole |= word.empty() || std::ranges::any_of(word, isUnknown);
        for (const Bit bit : word) {
            if (g.node(bit).kind != Kind::Register)
                continue;
            if (const auto same = takers.find(model.ungated(bit)); same == takers.end())
                take(model.ungated(bit));
            else if (++same->second == 1)
                stages.passed_on = true;
            else
                reads.bits.insert(stages.order.front());
        }
    }
}

void FFClassifier::proveShifts(const std::vector<CrossingReport>& crossings, const std::vector<FFEdge>& edges,
                               const std::vector<OutputRoute>& outputs) {
    std::unordered_set<std::string_view> memories;
    for (const auto& ff : ff_nodes_) {
        const auto* row = ff->variable ? ff->variable->getType().getArrayElementType() : nullptr;
        if (ff->storage_depth > 1 && (!row || row->getSelectableWidth() > 1))
            memories.insert(ff->hier_path);
    }
    std::unordered_map<std::string_view, bool> receivers; // whether they take more than the words of a memory
    for (const auto& crossing : crossings)                // such a word is data, which no flops can synchronize
        receivers[crossing.dest_signal] |= !memories.contains(crossing.source_signal);
    auto moves = [](const FFNode& ff) { // whether one of its bits can take what another one holds
        return std::ranges::any_of(ff.own_routes,
                                   [](const BitRoute& own) { return !own.positional || own.src_lo != own.dst_lo; });
    };
    std::unordered_set<std::string_view> later; // behind a first flop, where they can hold the other stages
    for (const auto& edge : edges)
        if (edge.dest && !edge.has_comb_logic && moves(*edge.dest) && receivers.contains(edge.source->hier_path) &&
            !receivers.contains(edge.dest->hier_path))
            later.insert(edge.dest->hier_path);
    for (const auto path : later)
        receivers.emplace(path, true);
    // A register that is split into slices has a node for each of them. One without inputs only resets.
    std::map<std::pair<const slang::ast::ValueSymbol*, const slang::ast::ProceduralBlockSymbol*>, int> nodes;
    for (const auto& ff : ff_nodes_)
        nodes[{ff->variable, ff->block}] += !ff->fanin_signals.empty();
    struct Layout { // how the stages lie in a register
        bool lanes;
        uint32_t word;
    };
    std::map<std::pair<const slang::ast::ValueSymbol*, uint32_t>, std::pair<ShiftStages, RegisterReads>> shifts;
    std::optional<PathUses> outside;
    auto pathsTo = [&](const slang::ast::ValueSymbol& reg) -> const std::vector<PathUses::Use>& {
        if (!outside) {
            compilation_.getRoot().visit(outside.emplace());
            for (const auto* sub : outside->routines)
                outside->follow(*sub);
        }
        return outside->found[&reg];
    };
    for (const auto& ff : ff_nodes_)
        if (ff->shift_stages && ff->variable && !receivers.empty()) {
            // The path can lead to any stage, and so can what a caller in another module reads.
            if (!pathsTo(*ff->variable).empty() || outside->written.contains(ff->variable))
                ff->shift_stages = 0;
        }
    std::unordered_map<const FFNode*, BitIntervals> reads;
    auto readElsewhere = [&](const FFNode& ff) { // the bits that something else reads, as the graph shows it
        if (reads.empty()) {
            for (const auto& node : ff_nodes_)
                reads[node.get()].assign(node->other_reads.begin(), node->other_reads.end());
            for (const auto& edge : edges) {
                for (const auto& route : edge.bit_routes)
                    reads[edge.source].emplace_back(route.src_lo, route.src_hi);
                if (edge.bit_routes.empty())
                    reads[edge.source].emplace_back(0, edge.source->bitSpan());
            }
            for (const auto& output : outputs)
                reads[output.source].emplace_back(output.bits.src_lo, output.bits.src_hi);
        }
        return uniteBits(reads[&ff], {});
    };
    // The simplest first, as the multipliers of a filter can use up the model.
    std::vector<FFNode*> simplest;
    for (const auto& ff : ff_nodes_)
        simplest.push_back(ff.get());
    std::ranges::stable_sort(simplest, {},
                             [](const FFNode* ff) { return std::pair(ff->fanin_signals.size(), ff->bitSpan()); });
    std::optional<BitModel> model;
    for (auto* ff : simplest) {
        const auto receiver = receivers.find(ff->hier_path);
        if (!ff->variable || !ff->block || receiver == receivers.end() || !receiver->second || ff->shift_stages ||
            nodes[{ff->variable, ff->block}] > 1)
            continue;
        const auto names = std::array{std::string(ff->variable->name), ff->variable->getHierarchicalPath()};
        const bool direct = std::ranges::any_of(ff->fanin_signals, [&](const auto& input) {
            return std::ranges::any_of(names, [&](const auto& name) {
                return input == name || input.starts_with(name + "."); // or a field of it
            });
        });
        // Its next value can have a name of its own, as in `s_d = {s[0], d}; s <= s_d;`.
        // shortcut: only for a flop that is all of its variable, or its bits would have other places in it
        BitIntervals taken;
        if (!direct) {
            if (!ff->parts.empty() || !moves(*ff))
                continue;
            taken = readElsewhere(*ff);
            if (taken == BitIntervals{{0, ff->bitSpan()}} && !later.contains(ff->hier_path))
                continue; // the first stage, too
        }
        const auto* owner = ff->variable->getParentScope()->getContainingInstance(); // can be an interface
        if (!owner)
            continue; // of a package, which any module can read
        const auto* module = ff->block->getParentScope()->getContainingInstance();
        auto visitBoth = [&](ShiftRegisterReads& reads) {
            module->visit(reads);
            if (owner != module)
                owner->visit(reads);
            reads.finish();
        };
        try {
            if (!model)
                model.emplace(compilation_);
            std::vector<Layout> layouts{{false, 1}, {true, 1}};
            const auto& type = ff->variable->getType();
            const uint32_t width = type.getBitWidth();
            if (type.isIntegral() && !type.isStruct() && type.hasFixedRange() && type.getFixedRange().width() == width)
                for (uint32_t word = 2; word <= width / 2; ++word)
                    if (width % word == 0)
                        layouts.push_back({false, word});
            for (const auto layout : layouts) {
                const auto [it, added] = shifts.try_emplace({ff->variable, layout.lanes ? 0 : layout.word});
                auto& [stages, readers] = it->second;
                const auto& order = stages.order;
                if (added) {
                    stages = shiftStages(*model, *ff->variable, layout.lanes, layout.word);
                    if (order.size() > 1 && !direct) { // others can read that name, too, which the graph shows
                        const auto bits = model->value(*ff->variable);
                        for (const auto& [low, high] : taken)
                            for (auto bit = low; bit < std::min<int64_t>(high, bits.size()); ++bit)
                                if (const auto stage = stages.elements.find(bits[bit]); stage != stages.elements.end())
                                    readers.bits.insert(stage->second);
                    } else if (order.size() > 1) {
                        const auto& paths = pathsTo(*ff->variable);
                        ShiftRegisterReads all(*ff->variable, layout.lanes, nullptr, outside->routines);
                        ShiftRegisterReads others(*ff->variable, layout.lanes, &stages.writtenBy, outside->routines);
                        visitBoth(all);
                        if (all.ordered) {
                            visitBoth(others);
                            addBlockReads(*model, *ff->variable, stages, temporaries_, others.other);
                        }
                        auto& relevant = all.ordered ? others : all;
                        for (const auto& use : paths) {
                            if (use.body == module)
                                continue;
                            if (use.read)
                                use.read->visit(relevant);
                            else
                                relevant.other.whole = true;
                        }
                        readers.whole = relevant.other.whole;
                        for (const auto bit : relevant.other.bits)
                            readers.bits.insert(stages.stageOf(bit));
                    }
                }
                const auto& written = stages.writtenBy[ff->block];
                if (order.size() < 2 || !std::ranges::all_of(order, [&](int64_t i) { return written.contains(i); }))
                    continue;
                if (!later.contains(ff->hier_path) && (readers.whole || readers.bits.contains(order.front()) ||
                                                       (stages.passed_on && !readers.bits.empty())))
                    continue; // something can read the first stage
                if (!ff->self_shift)
                    ff->self_shift = ff->proven_shift = true;
                const bool whole = ff->parts.empty(); // these count bits of the variable
                ff->shift_step = whole ? stages.step : 0;
                ff->shift_order = whole ? stages.bits : std::vector<int>{};
                if (!readers.whole &&
                    std::ranges::all_of(readers.bits, [&](int64_t stage) { return stage == order.back(); })) {
                    ff->enabled_shift = stages.enabled || stages.passed_on;
                    ff->shift_stages = ff->enabled_shift ? 0 : static_cast<int>(order.size());
                }
                break;
            }
        } catch (const BitGraph::TooLarge&) {
            return;
        }
    }
}

std::unordered_map<std::string, FFClassifier::ResetUse> FFClassifier::bindSgdcResets() {
    std::unordered_map<std::string, ResetUse> uses;
    for (const auto& ff : ff_nodes_) {
        const auto& guard = ff->async_guard;
        const auto pin = clock_db_.sgdc_reset_pins.find(guard.path);
        if (pin == clock_db_.sgdc_reset_pins.end())
            continue;
        const bool conflict = guard.high != pin->second.high;
        const auto record = [&](const std::string& name) {
            auto& use = uses[name];
            if (conflict)
                use.polarity_conflict = true;
            else
                ++use.matches;
        };
        record(pin->second.path);
        // A sibling of an alias must not count as a use of that alias.
        const auto& parents = clock_db_.sgdc_reset_parent;
        for (auto it = parents.find(guard.path); it != parents.end(); it = parents.find(it->second))
            if (clock_db_.sgdc_resets.contains(it->first) && !clock_db_.sgdc_reset_sync.at(it->first))
                record(it->first);
        if (conflict)
            continue;
        if (!ff->reset) {
            auto reset = std::make_unique<ResetSignal>();
            reset->hier_path = reset->declared_path = guard.path;
            reset->polarity = guard.high ? ResetSignal::Polarity::ActiveHigh : ResetSignal::Polarity::ActiveLow;
            reset->is_async = true;
            ff->reset = reset.get();
            clock_db_.resets.push_back(std::move(reset));
        }
    }
    return uses;
}

const std::vector<std::unique_ptr<FFNode>>& FFClassifier::getFFNodes() const {
    return ff_nodes_;
}

std::vector<std::unique_ptr<FFNode>> FFClassifier::releaseFFNodes() {
    return std::move(ff_nodes_);
}

const std::vector<LatchWarning>& FFClassifier::getLatchWarnings() const {
    return latch_warnings_;
}

const std::vector<FFClassificationError>& FFClassifier::getErrors() const {
    return errors_;
}

} // namespace sv_cdccheck
