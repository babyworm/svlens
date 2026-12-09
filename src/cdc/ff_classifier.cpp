#include "sv-cdccheck/ff_classifier.h"
#include "sv-cdccheck/clock_tree.h"
#include "sv-cdccheck/ast_utils.h"

#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/Type.h"
#include "slang/ast/symbols/AttributeSymbol.h"
#include "slang/ast/TimingControl.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/Expression.h"
#include "slang/ast/Statement.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/SemanticFacts.h"
#include "slang/ast/ASTVisitor.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <optional>
#include <set>

namespace sv_cdccheck {

FFClassifier::FFClassifier(slang::ast::Compilation& compilation,
                           ClockDatabase& clock_db)
    : compilation_(compilation), clock_db_(clock_db) {}

// Information extracted from one SignalEventControl
struct EventInfo {
    std::string signal_name;
    std::string signal_path;
    bool is_posedge = false;
    bool is_negedge = false;
};

static std::string eventSignalPath(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    if (expr.kind == EK::NamedValue)
        return expr.as<slang::ast::NamedValueExpression>().symbol.getHierarchicalPath();
    if (expr.kind == EK::HierarchicalValue)
        return expr.as<slang::ast::HierarchicalValueExpression>().symbol.getHierarchicalPath();
    if (expr.kind == EK::MemberAccess) {
        const auto& member = expr.as<slang::ast::MemberAccessExpression>();
        const auto base = eventSignalPath(member.value());
        return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
    }
    if (expr.kind == EK::Conversion)
        return eventSignalPath(expr.as<slang::ast::ConversionExpression>().operand());
    return {};
}

// Parse a single SignalEventControl into EventInfo
static EventInfo parseSignalEvent(const slang::ast::SignalEventControl& sec) {
    EventInfo info;
    info.signal_name = extractSignalName(sec.expr);
    info.signal_path = eventSignalPath(sec.expr);
    info.is_posedge = (sec.edge == slang::ast::EdgeKind::PosEdge);
    info.is_negedge = (sec.edge == slang::ast::EdgeKind::NegEdge);
    return info;
}

// Extract all signal events from a TimingControl (handles both single event and event list)
static std::vector<EventInfo> extractEvents(const slang::ast::TimingControl& timing) {
    std::vector<EventInfo> events;

    if (timing.kind == slang::ast::TimingControlKind::SignalEvent) {
        events.push_back(parseSignalEvent(timing.as<slang::ast::SignalEventControl>()));
    }
    else if (timing.kind == slang::ast::TimingControlKind::EventList) {
        auto& list = timing.as<slang::ast::EventListControl>();
        for (auto* ev : list.events) {
            if (ev && ev->kind == slang::ast::TimingControlKind::SignalEvent) {
                events.push_back(parseSignalEvent(ev->as<slang::ast::SignalEventControl>()));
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
    bool reset_is_async = false;
    ResetSignal::Polarity reset_polarity = ResetSignal::Polarity::ActiveLow;
};

static SensitivityInfo classifyEvents(const std::vector<EventInfo>& events,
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
            info.reset_is_async = true; // in sensitivity list = async reset
            info.reset_polarity = ev.is_negedge ?
                ResetSignal::Polarity::ActiveLow : ResetSignal::Polarity::ActiveHigh;
        }
    }

    // Fallback: if no clock found by name, use the first posedge signal
    if (info.clock_name.empty()) {
        for (auto& ev : events) {
            if (ev.is_posedge && !ClockTreeAnalyzer::isResetName(ev.signal_name)) {
                info.clock_name = ev.signal_name;
                info.clock_path = ev.signal_path;
                info.clock_edge = Edge::Posedge;
                break;
            }
        }
    }

    // Fallback: if still no clock, use first event
    if (info.clock_name.empty() && !events.empty()) {
        info.clock_name = events[0].signal_name;
        info.clock_path = events[0].signal_path;
        info.clock_edge = events[0].is_posedge ? Edge::Posedge : Edge::Negedge;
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

static BitIntervals intersectBits(const BitIntervals& a, const BitIntervals& b) {
    BitIntervals common;
    for (size_t i = 0, j = 0; i < a.size() && j < b.size();) {
        const int64_t low = std::max(a[i].first, b[j].first);
        const int64_t high = std::min(a[i].second, b[j].second);
        if (low < high)
            common.emplace_back(low, high);
        if (a[i].second < b[j].second)
            ++i;
        else
            ++j;
    }
    return common;
}

static bool coversAllBits(const BitIntervals& bits, int64_t width) {
    return std::any_of(bits.begin(), bits.end(),
                       [width](const auto& interval) { return interval.first <= 0 && interval.second >= width; });
}

// The bits a write to `target` sets, when it writes the whole variable (any
// width) or a constant part of it; empty for a dynamic index.
static BitIntervals targetBits(const slang::ast::Expression& target) {
    if (target.kind == slang::ast::ExpressionKind::NamedValue ||
        target.kind == slang::ast::ExpressionKind::MemberAccess)
        return {{0, kAllBits}};
    if (const auto span = constantBitSpan(target))
        return {{span->lsb, span->lsb + span->width}};
    return {};
}

// Per-variable assignment info for FF classification (LHS variable + RHS fanin)
struct FFAssignInfo {
    std::string lhs_name;
    std::vector<std::string> rhs_signals;
    std::vector<std::string> guard_signals;
    std::string declared_path;
    int lhs_width = 0;
    // Bits [first, second) of the variable this write copies unchanged from
    // one signal (copiesUnchanged); kAllBits for a whole variable. nullopt
    // when the write computes, resizes or moves bits.
    std::optional<std::pair<int64_t, int64_t>> copied_bits;
};

static bool hasSequentialEdgeEvent(const std::vector<EventInfo>& events) {
    return std::any_of(events.begin(), events.end(), [](const EventInfo& ev) {
        return ev.is_posedge || ev.is_negedge;
    });
}

// Collect variable names assigned in a statement (the FF registers) with fanin info
static void collectAssignedVars(const slang::ast::Statement& stmt, std::vector<std::string>& vars,
                                std::vector<FFAssignInfo>& assign_infos, const std::vector<std::string>& guards) {
    switch (stmt.kind) {
        case slang::ast::StatementKind::ExpressionStatement: {
            auto& exprStmt = stmt.as<slang::ast::ExpressionStatement>();
            auto& expr = exprStmt.expr;
            if (expr.kind == slang::ast::ExpressionKind::Assignment) {
                // LHS shape handling (NamedValue / paired Concatenation
                // / fallback broadcast) is shared with collectAssignments
                // in ast_utils.cpp -- both consumers need positional
                // bit-aware matching for the ZipCPU 2-FF concat idiom.
                const auto& assignment = expr.as<slang::ast::AssignmentExpression>();
                const auto& lhs = assignment.left();
                const bool directMember =
                    lhs.kind == slang::ast::ExpressionKind::MemberAccess && lhs.type && lhs.type->isIntegral();
                const std::string memberPath = directMember ? eventSignalPath(lhs) : std::string{};
                const int memberWidth = directMember ? static_cast<int>(lhs.type->getBitWidth()) : 0;
                splitAssignmentTargets(assignment, [&vars, &assign_infos, &guards, &memberPath, memberWidth](
                                                       std::string lhs_name, std::vector<std::string> rhs_signals,
                                                       const slang::ast::Expression& target,
                                                       const slang::ast::Expression* rhs) {
                    if (std::find(vars.begin(), vars.end(), lhs_name) == vars.end())
                        vars.push_back(lhs_name);
                    FFAssignInfo info;
                    info.lhs_name = std::move(lhs_name);
                    info.rhs_signals = std::move(rhs_signals);
                    info.guard_signals = guards;
                    info.declared_path = memberPath;
                    info.lhs_width = memberWidth;
                    if (rhs && copiesUnchanged(target, *rhs)) {
                        const auto bits = targetBits(target);
                        if (!bits.empty())
                            info.copied_bits = bits.front();
                    }
                    assign_infos.push_back(std::move(info));
                });
            }
            break;
        }
        case slang::ast::StatementKind::Timed: {
            auto& timed = stmt.as<slang::ast::TimedStatement>();
            collectAssignedVars(timed.stmt, vars, assign_infos, guards);
            break;
        }
        case slang::ast::StatementKind::Block: {
            auto& block = stmt.as<slang::ast::BlockStatement>();
            collectAssignedVars(block.body, vars, assign_infos, guards);
            break;
        }
        case slang::ast::StatementKind::List: {
            auto& list = stmt.as<slang::ast::StatementList>();
            for (auto* child : list.list)
                if (child)
                    collectAssignedVars(*child, vars, assign_infos, guards);
            break;
        }
        case slang::ast::StatementKind::Conditional: {
            auto& cond = stmt.as<slang::ast::ConditionalStatement>();
            auto conditionalGuards = guards;
            for (const auto& condition : cond.conditions)
                collectReferencedSignals(*condition.expr, conditionalGuards);
            collectAssignedVars(cond.ifTrue, vars, assign_infos, conditionalGuards);
            if (cond.ifFalse)
                collectAssignedVars(*cond.ifFalse, vars, assign_infos, conditionalGuards);
            break;
        }
        default: break;
    }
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
            const bool inverts = unary.op == slang::ast::UnaryOperator::LogicalNot ||
                                 (unary.op == slang::ast::UnaryOperator::BitwiseNot && cond.type &&
                                  cond.type->getBitWidth() == 1);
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
        default:
            return std::nullopt;
    }
}

// The bits of `var` that every pass through `stmt` writes. A bit some pass
// leaves alone holds its value: it has an enable in front of its D input. A
// write through a dynamic index sets no bit for sure. While the asynchronous
// reset is asserted the block runs only its reset branch, so a test of that
// reset counts only the other branch: a flop left out of a shared reset
// branch holds while the reset is asserted and nowhere else, as a flop reset
// to a constant does.
static BitIntervals bitsWrittenOnEveryPass(const slang::ast::Statement& stmt, const std::string& var,
                                           const AsyncReset* reset) {
    using SK = slang::ast::StatementKind;
    switch (stmt.kind) {
        case SK::ExpressionStatement: {
            const auto& expr = stmt.as<slang::ast::ExpressionStatement>().expr;
            if (expr.kind != slang::ast::ExpressionKind::Assignment)
                return {};
            BitIntervals written;
            splitAssignmentTargets(expr.as<slang::ast::AssignmentExpression>(),
                                   [&](std::string lhs_name, std::vector<std::string>,
                                       const slang::ast::Expression& target, const slang::ast::Expression*) {
                                       if (lhs_name == var)
                                           written = uniteBits(std::move(written), targetBits(target));
                                   });
            return written;
        }
        case SK::Timed:
            return bitsWrittenOnEveryPass(stmt.as<slang::ast::TimedStatement>().stmt, var, reset);
        case SK::Block:
            return bitsWrittenOnEveryPass(stmt.as<slang::ast::BlockStatement>().body, var, reset);
        case SK::List: {
            BitIntervals written;
            for (const auto* child : stmt.as<slang::ast::StatementList>().list)
                if (child)
                    written = uniteBits(std::move(written), bitsWrittenOnEveryPass(*child, var, reset));
            return written;
        }
        case SK::Conditional: {
            const auto& cond = stmt.as<slang::ast::ConditionalStatement>();
            if (reset && cond.conditions.size() == 1 && !cond.conditions[0].pattern) {
                if (const auto inReset = valueWhileReset(*cond.conditions[0].expr, *reset)) {
                    const slang::ast::Statement* running = *inReset ? cond.ifFalse : &cond.ifTrue;
                    return running ? bitsWrittenOnEveryPass(*running, var, reset) : BitIntervals{};
                }
            }
            if (!cond.ifFalse)
                return {};
            return intersectBits(bitsWrittenOnEveryPass(cond.ifTrue, var, reset),
                                 bitsWrittenOnEveryPass(*cond.ifFalse, var, reset));
        }
        default:
            return {};
    }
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
    explicit ShiftRegisterReads(const slang::ast::ValueSymbol& reg) : reg_(reg) {}

    RegisterReads own;
    RegisterReads other;
    bool shift_shaped = true; // every own write is a constant, a plain copy, or a concat of copies and slices

    void handle(const slang::ast::AssignmentExpression& assign) {
        if (!writes(assign.left())) {
            visitDefault(assign);
            return;
        }
        const auto& rhs = assign.right();
        std::vector<std::string> signals;
        collectReferencedSignals(rhs, signals);
        if (!signals.empty() && !isShiftOperand(rhs)) {
            if (rhs.kind != slang::ast::ExpressionKind::Concatenation) {
                shift_shaped = false;
            } else {
                for (const auto* operand : rhs.as<slang::ast::ConcatenationExpression>().operands())
                    shift_shaped &= operand && isShiftOperand(*operand);
            }
        }
        current_ = &own;
        rhs.visit(*this);
        current_ = &other;
    }
    void handle(const slang::ast::ElementSelectExpression& select) {
        if (!isRegister(select.value())) {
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
    }
    void handle(const slang::ast::RangeSelectExpression& select) {
        if (!isRegister(select.value())) {
            visitDefault(select);
            return;
        }
        const auto* left = select.left().getConstant();
        const auto* right = select.right().getConstant();
        const auto l = left && *left && left->isInteger() ? left->integer().as<int64_t>() : std::nullopt;
        const auto r = right && *right && right->isInteger() ? right->integer().as<int64_t>() : std::nullopt;
        if (select.getSelectionKind() != slang::ast::RangeSelectionKind::Simple || !l || !r) {
            current_->whole = true;
            return;
        }
        for (auto b = std::min(*l, *r); b <= std::max(*l, *r); ++b)
            current_->bits.insert(b);
    }
    void handle(const slang::ast::NamedValueExpression& named) {
        if (&named.symbol == &reg_)
            current_->whole = true;
    }
    void handle(const slang::ast::InstanceSymbol& inst) { inst.visitExprs(*this); }
    // A register that is itself a port is read outside this module, where
    // this scan cannot see which bits are used.
    void handle(const slang::ast::PortSymbol& port) {
        if (port.internalSymbol == &reg_)
            other.whole = true;
        visitDefault(port);
    }
    void handle(const slang::ast::GenerateBlockSymbol& block) {
        if (!block.isUninstantiated)
            visitDefault(block);
    }

private:
    bool isRegister(const slang::ast::Expression& expr) const {
        return expr.kind == slang::ast::ExpressionKind::NamedValue &&
               &expr.as<slang::ast::NamedValueExpression>().symbol == &reg_;
    }
    bool writes(const slang::ast::Expression& lhs) const {
        using EK = slang::ast::ExpressionKind;
        switch (lhs.kind) {
            case EK::NamedValue:
                return isRegister(lhs);
            case EK::ElementSelect:
                return writes(lhs.as<slang::ast::ElementSelectExpression>().value());
            case EK::RangeSelect:
                return writes(lhs.as<slang::ast::RangeSelectExpression>().value());
            case EK::Concatenation: {
                const auto operands = lhs.as<slang::ast::ConcatenationExpression>().operands();
                return std::any_of(operands.begin(), operands.end(),
                                   [&](const slang::ast::Expression* operand) { return operand && writes(*operand); });
            }
            default:
                return false;
        }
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
    RegisterReads* current_ = &other;
};

} // namespace

// A self-shift register is a synchronizer, one stage per element of its
// (outer) packed range, only when it moves its elements one place without
// logic and nothing but the element shifted out last leaves it: its own
// writes read the other N-1 elements, and every other read in its module
// reads that last one. Returns N, or 0 for a deserializer read in parallel,
// an LFSR, q <= q ^ d, or anything not read by constant index.
static int shiftSynchronizerStages(const slang::ast::VariableSymbol& reg, const slang::ast::Scope& scope) {
    const auto& type = reg.getType();
    if (!type.isIntegral() || !type.hasFixedRange())
        return 0;
    const slang::ast::Scope* body = &scope;
    while (body && body->asSymbol().kind != slang::ast::SymbolKind::InstanceBody)
        body = body->asSymbol().getParentScope();
    if (!body)
        return 0;
    ShiftRegisterReads reads(reg);
    body->asSymbol().as<slang::ast::InstanceBodySymbol>().visit(reads);
    const auto range = type.getFixedRange();
    if (range.width() < 2 || !reads.shift_shaped || reads.own.whole || reads.other.whole ||
        reads.own.bits.size() + 1 != static_cast<size_t>(range.width()))
        return 0;
    std::optional<int64_t> tail;
    int missing = 0;
    for (int64_t element = range.lower(); element <= range.upper(); ++element) {
        if (!reads.own.bits.contains(element)) {
            tail = element;
            ++missing;
        }
    }
    const bool tailOnly = std::all_of(reads.other.bits.begin(), reads.other.bits.end(),
                                      [&](int64_t element) { return element == tail; });
    return missing == 1 && tailOnly ? static_cast<int>(range.width()) : 0;
}

// Forward declarations
static void processInstance(const slang::ast::InstanceSymbol& inst,
                            const std::string& prefix,
                            const std::string& primitive_name,
                            ClockDatabase& clock_db,
                            std::vector<std::unique_ptr<FFNode>>& ff_nodes,
                            std::vector<LatchWarning>& latch_warnings,
                            std::vector<FFClassificationError>& errors);

static void processMembers(const slang::ast::Scope& scope, const std::string& inst_path, const std::string& module_path,
                           const std::string& primitive_name, ClockDatabase& clock_db,
                           std::vector<std::unique_ptr<FFNode>>& ff_nodes, std::vector<LatchWarning>& latch_warnings,
                           std::vector<FFClassificationError>& errors);

// Walk an instance and extract FFs from always_ff blocks
static void processInstance(const slang::ast::InstanceSymbol& inst,
                            const std::string& prefix,
                            const std::string& primitive_name,
                            ClockDatabase& clock_db,
                            std::vector<std::unique_ptr<FFNode>>& ff_nodes,
                            std::vector<LatchWarning>& latch_warnings,
                            std::vector<FFClassificationError>& errors) {
    std::string inst_path = prefix.empty() ?
        std::string(inst.name) : prefix + "." + std::string(inst.name);

    processMembers(inst.body, inst_path, inst_path, primitive_name, clock_db, ff_nodes, latch_warnings, errors);
}

// Walk members of any scope (InstanceBody, GenerateBlock, etc.)
static void processMembers(const slang::ast::Scope& scope, const std::string& inst_path, const std::string& module_path,
                           const std::string& primitive_name, ClockDatabase& clock_db,
                           std::vector<std::unique_ptr<FFNode>>& ff_nodes, std::vector<LatchWarning>& latch_warnings,
                           std::vector<FFClassificationError>& errors) {
    for (auto& member : scope.members()) {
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
                inner_stmt = &timed.stmt;
            }

            if (!timing) continue;

            // Extract clock and reset from sensitivity list
            auto events = extractEvents(*timing);
            if (block.procedureKind == slang::ast::ProceduralBlockKind::Always &&
                !hasSequentialEdgeEvent(events))
                continue;
            bool multi_clock = false;
            auto sens = classifyEvents(events, &multi_clock);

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

            if (sens.clock_name.empty()) continue;

            // Find or create the domain for this clock
            ClockDomain* domain = nullptr;

            // 1) Clock net lookup: the clock may have been propagated through
            //    port connections with a different name (e.g., proc_clk <- sys_clk).
            //    Search clock nets by matching instance + clock name patterns,
            //    walking ALL ancestor scopes -- needed when the FF lives inside
            //    a deep generate block (`u_sub.gen_blk[1].i_sync`) but the
            //    propagated ClockNet lives on the enclosing instance scope
            //    (`u_sub.clk_i`).
            std::vector<std::string> candidate_paths;
            candidate_paths.push_back(inst_path + "." + sens.clock_name);
            // Ancestor walk: try every prefix of inst_path with the
            // clock name suffix appended. This is what unblocks
            // genvar-wrapped synchronizers in pulp/cdc_fifo_gray. An
            // unqualified `clk_i` may be a different physical source, so
            // global name matching belongs after this scoped walk.
            std::string ancestor = inst_path;
            while (true) {
                auto pos = ancestor.rfind('.');
                if (pos == std::string::npos)
                    break;
                ancestor = ancestor.substr(0, pos);
                candidate_paths.push_back(ancestor + "." + sens.clock_name);
            }
            // An explicitly declared generated clock overrides a propagated
            // master net only at its scoped target. A generated source named
            // `clk_i` in a sibling instance must not preempt this FF's net.
            for (auto& src : clock_db.sources) {
                if (src->type == ClockSource::Type::Generated &&
                    std::find(candidate_paths.begin(), candidate_paths.end(), src->origin_signal) !=
                        candidate_paths.end()) {
                    domain = clock_db.findOrCreateDomain(src.get(), sens.clock_edge);
                    break;
                }
            }
            // Use clock_db.net_by_path hash (O(1) per candidate)
            // instead of a linear scan over clock_db.nets. The
            // ancestor walk is itself O(D) where D is hierarchy
            // depth, so total cost stays O(D) instead of the
            // previous O(D * N_nets). (Code-reviewer Round 12 #1.)
            for (auto& cp : candidate_paths) {
                if (domain)
                    break;
                auto net_it = clock_db.net_by_path.find(cp);
                if (net_it != clock_db.net_by_path.end()) {
                    domain = clock_db.findOrCreateDomain(net_it->second->source, sens.clock_edge);
                    break;
                }
            }

            // 2) Reuse an inferred clock already attached to this exact
            // declaration (other FFs in the same module may share it).
            if (!domain && !sens.clock_path.empty()) {
                for (auto& src : clock_db.sources) {
                    if (src->origin_signal == sens.clock_path) {
                        domain = clock_db.findOrCreateDomain(src.get(), sens.clock_edge);
                        break;
                    }
                }
            }

            // 3) Only fall back to a global source name when no scoped net
            // or exact inferred origin exists. A child `clk_i` can be wired
            // to a different parent clock even when the top has a `clk_i`.
            // A qualified auto-detected origin belongs to one instance;
            // matching its leaf globally merges unrelated data clocks.
            if (!domain) {
                for (auto& src : clock_db.sources) {
                    const bool scoped_auto = src->type == ClockSource::Type::AutoDetected &&
                                             src->origin_signal.find('.') != std::string::npos;
                    if (src->origin_signal == sens.clock_name || (!scoped_auto && src->name == sens.clock_name)) {
                        domain = clock_db.findOrCreateDomain(src.get(), sens.clock_edge);
                        break;
                    }
                }
            }

            // 4) If clock not found in db, create an auto-detected source
            if (!domain) {
                auto src = std::make_unique<ClockSource>();
                src->id = "auto_ff_" + sens.clock_name;
                src->name = sens.clock_name;
                src->type = ClockSource::Type::AutoDetected;
                src->origin_signal = sens.clock_path.empty() ? inst_path + "." + sens.clock_name : sens.clock_path;
                auto* src_ptr = clock_db.addSource(std::move(src));
                domain = clock_db.findOrCreateDomain(src_ptr, sens.clock_edge);
            }

            // Create reset signal if present
            ResetSignal* reset_ptr = nullptr;
            if (!sens.reset_name.empty()) {
                auto reset = std::make_unique<ResetSignal>();
                reset->hier_path = inst_path + "." + sens.reset_name;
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
            if (inner_stmt)
                collectAssignedVars(*inner_stmt, assigned_vars, assign_infos, {});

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
                ff->clock_path = sens.clock_path;
                ff->reset = reset_ptr;
                ff->primitive_name = primitive_name;
                ff->module_path = module_path;
                ff->fanin_populated = true;
                ff->location = block.location;
                ff_nodes.push_back(std::move(ff));
            } else {
                for (auto& var_name : assigned_vars) {
                    auto ff = std::make_unique<FFNode>();
                    ff->hier_path = inst_path + "." + var_name;
                    ff->domain = domain;
                    ff->clock_path = sens.clock_path;
                    ff->reset = reset_ptr;
                    ff->primitive_name = primitive_name;
                    ff->module_path = module_path;
                    ff->location = block.location;

                    // Look up the slang VariableSymbol for `var_name` in
                    // the enclosing scope so we can record the bit width.
                    // Width feeds the wide-bus-CDC rule (Ac_cdc04) in
                    // sync_verifier.
                    const slang::ast::VariableSymbol* varSymbol = nullptr;
                    for (auto& sm : scope.members()) {
                        if (sm.kind != slang::ast::SymbolKind::Variable) continue;
                        if (std::string(sm.name) != var_name) continue;
                        auto& var = sm.as<slang::ast::VariableSymbol>();
                        varSymbol = &var;
                        ff->location = var.location;
                        ff->declared_path = var.getHierarchicalPath();
                        auto& type = var.getType();
                        if (type.isIntegral()) {
                            ff->width = static_cast<int>(type.getBitWidth());
                        }
                        break;
                    }
                    if (ff->declared_path.empty()) {
                        for (const auto& ai : assign_infos) {
                            if (ai.lhs_name == var_name && !ai.declared_path.empty()) {
                                ff->declared_path = ai.declared_path;
                                ff->width = ai.lhs_width;
                                break;
                            }
                        }
                    }

                    // Populate fanin_signals from all assignments to this variable
                    bool copiesOnly = true;
                    BitIntervals copied;
                    for (auto& ai : assign_infos) {
                        if (ai.lhs_name == var_name) {
                            copiesOnly &= ai.rhs_signals.empty() || ai.copied_bits.has_value();
                            if (ai.copied_bits)
                                copied = uniteBits(std::move(copied), {*ai.copied_bits});
                            for (auto& rhs : ai.rhs_signals) {
                                if (std::find(ff->fanin_signals.begin(),
                                              ff->fanin_signals.end(),
                                              rhs) == ff->fanin_signals.end()) {
                                    ff->fanin_signals.push_back(rhs);
                                }
                            }
                            for (const auto& guard : ai.guard_signals) {
                                if (std::find(ff->capture_conditions.begin(), ff->capture_conditions.end(), guard) ==
                                    ff->capture_conditions.end())
                                    ff->capture_conditions.push_back(guard);
                            }
                        }
                    }
                    // Mark that the always_ff body was walked. If
                    // fanin_signals is empty AFTER this walk, the FF
                    // genuinely has no runtime data inputs (e.g., its
                    // only assignment is to a parameter which was
                    // filtered) -- distinct from "fanin not collected
                    // because we didn't walk the body".
                    ff->fanin_populated = true;

                    // Synchronizer stage shape: every bit written every clock
                    // outside an asynchronous reset, each write a copy or a
                    // constant, and every bit copied by some write (a bit only
                    // ever set to a constant is a tie-off, not a stage): a
                    // plain copy (plain_capture), or a shift-register
                    // synchronizer (the SyncVerifier::isSelfShiftRegister
                    // fanin {self, input}).
                    const bool everyClock =
                        inner_stmt && coversAllBits(bitsWrittenOnEveryPass(*inner_stmt, var_name,
                                                                           asyncReset ? &*asyncReset : nullptr),
                                                    ff->width);
                    ff->plain_capture = everyClock && copiesOnly && coversAllBits(copied, ff->width);
                    if (everyClock && varSymbol && ff->width >= 2 && ff->fanin_signals.size() == 2 &&
                        std::find(ff->fanin_signals.begin(), ff->fanin_signals.end(), var_name) !=
                            ff->fanin_signals.end())
                        ff->shift_stages = shiftSynchronizerStages(*varSymbol, scope);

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

            if (is_lib_ff) {
                std::string child_path = inst_path + "." + std::string(child_inst.name);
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
                                    if (src->origin_signal == clk_sig ||
                                        src->name == clk_sig) {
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
                ff->module_path = child_path;
                ff->location = child_inst.location;
                ff->plain_capture = true; // a flip-flop cell: D to Q, no logic svlens can see
                ff_nodes.push_back(std::move(ff));
            } else {
                // Recurse into child instances (non-library cells)
                processInstance(child_inst,
                              inst_path, def_name, clock_db, ff_nodes, latch_warnings, errors);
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
                processMembers(gen, gen_path, module_path, primitive_name, clock_db, ff_nodes, latch_warnings, errors);
            }
        }

        if (member.kind == slang::ast::SymbolKind::GenerateBlockArray) {
            auto& arr = member.as<slang::ast::GenerateBlockArraySymbol>();
            for (auto* entry : arr.entries) {
                if (entry && !entry->isUninstantiated) {
                    std::string entry_name = entry->getExternalName();
                    if (entry_name.empty())
                        entry_name = std::string(arr.name);
                    std::string entry_path = inst_path + "." + entry_name;
                    processMembers(*entry, entry_path, module_path, primitive_name, clock_db, ff_nodes, latch_warnings,
                                   errors);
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
        processInstance(*inst, "", std::string(inst->getDefinition().name), clock_db_, ff_nodes_, latch_warnings_,
                        errors_);
    }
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
