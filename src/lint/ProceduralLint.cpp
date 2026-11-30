// Procedural lint family: sensitivity lists, delays, latches, reassignment,
// case labels, loops, initial blocks and FSM state reachability.

#include "RtlLintUtil.h"
#include "lint/LintRules.h"

#include <slang/ast/ASTVisitor.h>
#include <slang/ast/EvalContext.h>
#include <slang/ast/Statement.h>
#include <slang/ast/TimingControl.h>
#include <slang/ast/expressions/AssignmentExpressions.h>
#include <slang/ast/expressions/CallExpression.h>
#include <slang/ast/expressions/ConversionExpression.h>
#include <slang/ast/expressions/LiteralExpressions.h>
#include <slang/ast/expressions/MiscExpressions.h>
#include <slang/ast/expressions/OperatorExpressions.h>
#include <slang/ast/statements/ConditionalStatements.h>
#include <slang/ast/statements/LoopStatements.h>
#include <slang/ast/statements/MiscStatements.h>
#include <slang/ast/symbols/BlockSymbols.h>
#include <slang/ast/symbols/InstanceSymbols.h>
#include <slang/ast/symbols/MemberSymbols.h>
#include <slang/ast/symbols/SubroutineSymbols.h>
#include <slang/ast/symbols/VariableSymbols.h>
#include <slang/ast/types/AllTypes.h>

#include <fmt/core.h>

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace connect {

namespace {

using namespace slang::ast;
using namespace lintutil;
using EK = ExpressionKind;

// Nets and variables; parameters, enum values and genvars are constants.
bool isSignal(const ValueSymbol& symbol) {
    return symbol.kind == SymbolKind::Variable || symbol.kind == SymbolKind::Net;
}

bool isDesignSignal(const ValueSymbol& symbol) {
    return isSignal(symbol) && !isLocalVariable(symbol);
}

bool overlaps(const Slice& a, const Slice& b) {
    return a.sym == b.sym && a.lo <= b.hi && b.lo <= a.hi;
}

bool isIncDec(UnaryOperator op) {
    return op == UnaryOperator::Preincrement || op == UnaryOperator::Predecrement ||
           op == UnaryOperator::Postincrement || op == UnaryOperator::Postdecrement;
}

const Expression& stripImplicit(const Expression& expr) {
    const Expression* e = &expr;
    while (e->kind == EK::Conversion && e->as<ConversionExpression>().isImplicit())
        e = &e->as<ConversionExpression>().operand();
    return *e;
}

// Scope used to evaluate constant expressions that slang did not fold.
thread_local const Symbol* gEvalScope = nullptr;

std::optional<slang::ConstantValue> constantOf(const Expression& expr) {
    if (const auto* constant = expr.getConstant(); constant && *constant)
        return *constant;
    if (!gEvalScope)
        return std::nullopt;
    std::vector<Slice> refs;
    collectAllRefs(expr, refs);
    for (const auto& ref : refs) {
        if (ref.sym && isSignal(*ref.sym))
            return std::nullopt;
    }
    EvalContext context(*gEvalScope);
    auto value = expr.eval(context);
    if (!value)
        return std::nullopt;
    return value;
}

bool isDelay(const TimingControl& timing) {
    return timing.kind == TimingControlKind::Delay || timing.kind == TimingControlKind::Delay3;
}

bool isEventControl(const TimingControl& timing) {
    switch (timing.kind) {
    case TimingControlKind::SignalEvent:
    case TimingControlKind::EventList:
    case TimingControlKind::ImplicitEvent:
    case TimingControlKind::RepeatedEvent:
        return true;
    default:
        return false;
    }
}

// ---- ordered read/write accesses --------------------------------------------

// Design signals a user subroutine body touches directly (not via its
// arguments), following nested calls. Used to keep reads hidden in a function
// body visible to rules that would otherwise call a value unread.
void collectCalleeReads(const Expression& expr, std::vector<Slice>& refs,
                        std::unordered_set<const SubroutineSymbol*>& visited) {
    auto visitor = makeVisitor([&](auto& self, const CallExpression& call) {
        if (const auto* const* sub = std::get_if<const SubroutineSymbol*>(&call.subroutine);
            sub && *sub && !call.isSystemCall() && visited.insert(*sub).second) {
            auto body = makeVisitor(
                [&](auto&, const NamedValueExpression& named) {
                    if (isDesignSignal(named.symbol))
                        refs.push_back(wholeSlice(named.symbol));
                },
                [&](auto&, const HierarchicalValueExpression& hier) {
                    if (isDesignSignal(hier.symbol))
                        refs.push_back(wholeSlice(hier.symbol));
                },
                [&](auto& inner, const CallExpression& nested) {
                    collectCalleeReads(nested, refs, visited);
                    inner.visitDefault(nested);
                });
            (*sub)->getBody().visit(body);
        }
        self.visitDefault(call);
    });
    expr.visit(visitor);
}

struct Access {
    Slice slice;
    bool write = false;
    bool nonBlocking = false;
    uint32_t stmt = 0; // ordinal of the leaf statement performing the access
    slang::SourceLocation location;
};

// Flattens a statement tree into reads and writes in execution order.
class AccessCollector {
public:
    std::vector<Access> accesses;
    // Also count reads inside called function bodies and immediate assertions.
    // Only rules that report unread values use this, so it can hide findings
    // but never add them.
    bool deep = false;

    void statement(const Statement& stmt) {
        switch (stmt.kind) {
        case StatementKind::List:
            for (const auto* child : stmt.as<StatementList>().list) {
                if (child)
                    statement(*child);
            }
            return;
        case StatementKind::Block:
            statement(stmt.as<BlockStatement>().body);
            return;
        case StatementKind::Timed:
            statement(stmt.as<TimedStatement>().stmt);
            return;
        case StatementKind::ExpressionStatement:
            ++ordinal_;
            expression(stmt.as<ExpressionStatement>().expr);
            return;
        case StatementKind::VariableDeclaration: {
            ++ordinal_;
            const auto& symbol = stmt.as<VariableDeclStatement>().symbol;
            if (const auto* init = symbol.getInitializer()) {
                reads(*init);
                push(wholeSlice(symbol), true, false, stmt.sourceRange.start());
            }
            return;
        }
        case StatementKind::Conditional: {
            ++ordinal_;
            const auto& conditional = stmt.as<ConditionalStatement>();
            if (conditional.conditions.size() == 1 && !conditional.conditions.front().pattern) {
                // Statically dead branches (e.g. disabled by a parameter) are skipped.
                if (const auto value = constantOf(*conditional.conditions.front().expr)) {
                    if (value->isTrue())
                        statement(conditional.ifTrue);
                    else if (conditional.ifFalse)
                        statement(*conditional.ifFalse);
                    return;
                }
            }
            for (const auto& condition : conditional.conditions)
                reads(*condition.expr);
            statement(conditional.ifTrue);
            if (conditional.ifFalse)
                statement(*conditional.ifFalse);
            return;
        }
        case StatementKind::Case: {
            ++ordinal_;
            const auto& caseStmt = stmt.as<CaseStatement>();
            reads(caseStmt.expr);
            for (const auto& item : caseStmt.items) {
                for (const auto* itemExpr : item.expressions)
                    reads(*itemExpr);
            }
            for (const auto& item : caseStmt.items) {
                if (item.stmt)
                    statement(*item.stmt);
            }
            if (caseStmt.defaultCase)
                statement(*caseStmt.defaultCase);
            return;
        }
        case StatementKind::ForLoop: {
            ++ordinal_;
            const auto& loop = stmt.as<ForLoopStatement>();
            for (const auto* var : loop.loopVars) {
                if (const auto* init = var->getInitializer())
                    reads(*init);
                push(wholeSlice(*var), true, false, var->location);
            }
            for (const auto* init : loop.initializers)
                expression(*init);
            if (loop.stopExpr)
                reads(*loop.stopExpr);
            statement(loop.body);
            ++ordinal_;
            for (const auto* step : loop.steps)
                expression(*step);
            return;
        }
        case StatementKind::RepeatLoop:
            ++ordinal_;
            reads(stmt.as<RepeatLoopStatement>().count);
            statement(stmt.as<RepeatLoopStatement>().body);
            return;
        case StatementKind::WhileLoop:
            ++ordinal_;
            reads(stmt.as<WhileLoopStatement>().cond);
            statement(stmt.as<WhileLoopStatement>().body);
            return;
        case StatementKind::DoWhileLoop:
            statement(stmt.as<DoWhileLoopStatement>().body);
            ++ordinal_;
            reads(stmt.as<DoWhileLoopStatement>().cond);
            return;
        case StatementKind::ForeachLoop:
            statement(stmt.as<ForeachLoopStatement>().body);
            return;
        case StatementKind::ForeverLoop:
            statement(stmt.as<ForeverLoopStatement>().body);
            return;
        case StatementKind::Return:
            ++ordinal_;
            if (const auto* expr = stmt.as<ReturnStatement>().expr)
                reads(*expr);
            return;
        case StatementKind::Wait:
            ++ordinal_;
            reads(stmt.as<WaitStatement>().cond);
            statement(stmt.as<WaitStatement>().stmt);
            return;
        case StatementKind::ImmediateAssertion: {
            if (!deep)
                return;
            ++ordinal_;
            const auto& assertion = stmt.as<ImmediateAssertionStatement>();
            reads(assertion.cond);
            if (assertion.ifTrue)
                statement(*assertion.ifTrue);
            if (assertion.ifFalse)
                statement(*assertion.ifFalse);
            return;
        }
        default:
            return;
        }
    }

    void expression(const Expression& expr) {
        switch (expr.kind) {
        case EK::Assignment: {
            const auto& assign = expr.as<AssignmentExpression>();
            if (!assign.isLValueArg()) {
                reads(assign.right());
                if (assign.isCompound())
                    reads(assign.left());
            }
            target(assign.left(), assign.isNonBlocking(), assign.sourceRange.start());
            return;
        }
        case EK::UnaryOp: {
            const auto& unary = expr.as<UnaryExpression>();
            if (isIncDec(unary.op)) {
                reads(unary.operand());
                target(unary.operand(), false, expr.sourceRange.start());
                return;
            }
            reads(expr);
            return;
        }
        case EK::Call: {
            const auto& call = expr.as<CallExpression>();
            for (const auto* arg : call.arguments()) {
                if (arg && arg->kind == EK::Assignment && call.isSystemCall())
                    continue; // e.g. $readmemh(file, mem): not a design write
                if (arg && arg->kind == EK::Assignment)
                    expression(*arg);
                else if (arg)
                    reads(*arg);
            }
            return;
        }
        default:
            reads(expr);
            return;
        }
    }

    void reads(const Expression& expr) {
        std::vector<Slice> refs;
        collectAllRefs(expr, refs);
        if (deep) {
            std::unordered_set<const SubroutineSymbol*> visited;
            collectCalleeReads(expr, refs, visited);
        }
        for (const auto& ref : refs)
            push(ref, false, false, expr.sourceRange.start());
    }

private:
    uint32_t ordinal_ = 0;

    void target(const Expression& lhs, bool nonBlocking, slang::SourceLocation location) {
        std::vector<TargetPart> targets;
        std::vector<Slice> controls;
        flattenTargets(lhs, 0, targets, controls);
        for (const auto& control : controls)
            push(control, false, false, location);
        for (const auto& part : targets)
            push(part.dst, true, nonBlocking, location);
    }

    void push(const Slice& slice, bool write, bool nonBlocking, slang::SourceLocation location) {
        if (!slice.sym || !isSignal(*slice.sym))
            return;
        accesses.push_back({slice, write, nonBlocking, ordinal_, location});
    }
};

std::vector<Access> accessesOf(const Statement& stmt, bool deep = false) {
    AccessCollector collector;
    collector.deep = deep;
    collector.statement(stmt);
    return std::move(collector.accesses);
}

std::vector<Access> accessesOf(const Expression& expr, bool deep = false) {
    AccessCollector collector;
    collector.deep = deep;
    collector.expression(expr);
    return std::move(collector.accesses);
}

// ---- definite-assignment bit sets ---------------------------------------------

constexpr uint32_t kMaxTrackedBits = 4096;

// Per-symbol assigned bits. Symbols wider than kMaxTrackedBits use one bit.
using BitMap = std::unordered_map<const ValueSymbol*, std::vector<bool>>;

void markBits(BitMap& map, const Slice& slice) {
    const uint32_t width = bitstreamWidth(slice.sym->getType());
    auto& bits = map[slice.sym];
    if (width > kMaxTrackedBits) {
        bits.assign(1, true);
        return;
    }
    bits.resize(width, false);
    for (uint32_t bit = slice.lo; bit <= slice.hi && bit < width; ++bit)
        bits[bit] = true;
}

BitMap intersect(const BitMap& a, const BitMap& b) {
    BitMap result;
    for (const auto& [symbol, bits] : a) {
        auto it = b.find(symbol);
        if (it == b.end())
            continue;
        std::vector<bool> both(std::min(bits.size(), it->second.size()));
        bool any = false;
        for (size_t i = 0; i < both.size(); ++i) {
            both[i] = bits[i] && it->second[i];
            any = any || both[i];
        }
        if (any)
            result.emplace(symbol, std::move(both));
    }
    return result;
}

// True when the case items select a branch for every selector value.
bool caseIsFull(const CaseStatement& caseStmt) {
    if (caseStmt.defaultCase)
        return true;
    if (caseStmt.check == UniquePriorityCheck::Unique || caseStmt.check == UniquePriorityCheck::Priority)
        return true;
    if (caseStmt.condition == CaseStatementCondition::Inside || !caseStmt.expr.type ||
        !caseStmt.expr.type->isIntegral())
        return false;
    const auto& selectorType = stripImplicit(caseStmt.expr).type->getCanonicalType();
    std::vector<slang::SVInt> labels;
    for (const auto& item : caseStmt.items) {
        for (const auto* itemExpr : item.expressions) {
            const auto constant = constantOf(*itemExpr);
            if (!constant || !constant->isInteger())
                return false;
            labels.push_back(constant->integer());
        }
    }
    if (selectorType.kind == SymbolKind::EnumType) {
        for (const auto& value : selectorType.as<EnumType>().values()) {
            const auto& v = value.getValue();
            if (!v.isInteger())
                return false;
            const bool found = std::any_of(labels.begin(), labels.end(), [&](const slang::SVInt& label) {
                return label.getBitWidth() >= v.integer().getBitWidth() &&
                       static_cast<bool>(label == v.integer().extend(label.getBitWidth(), false));
            });
            if (!found)
                return false;
        }
        return true;
    }
    const uint64_t width = caseStmt.expr.type->getBitWidth();
    if (width == 0 || width > 16)
        return false;
    struct Pattern {
        uint64_t value;
        uint64_t care;
    };
    std::vector<Pattern> patterns;
    for (const auto& value : labels) {
        Pattern pattern{0, 0};
        for (uint32_t bit = 0; bit < width; ++bit) {
            const auto logic = bit < value.getBitWidth() ? value[static_cast<int32_t>(bit)] : slang::logic_t(false);
            const bool wildcard =
                (logic.value == slang::logic_t::Z_VALUE && caseStmt.condition != CaseStatementCondition::Normal) ||
                (logic.value == slang::logic_t::X_VALUE && caseStmt.condition == CaseStatementCondition::WildcardXOrZ);
            if (wildcard)
                continue;
            if (logic.isUnknown())
                return false;
            pattern.care |= uint64_t{1} << bit;
            if (logic.value == 1)
                pattern.value |= uint64_t{1} << bit;
        }
        patterns.push_back(pattern);
    }
    for (uint64_t candidate = 0; candidate < (uint64_t{1} << width); ++candidate) {
        if (!std::any_of(patterns.begin(), patterns.end(),
                         [&](const Pattern& p) { return (candidate & p.care) == p.value; }))
            return false;
    }
    return true;
}

// Must/may assignment flow for latch inference in level-sensitive blocks.
class AssignFlow {
public:
    explicit AssignFlow(const Symbol& context) : context_(context) {}

    BitMap may;
    std::unordered_map<const ValueSymbol*, slang::SourceLocation> firstWrite;

    BitMap flow(const Statement& stmt, BitMap must) {
        switch (stmt.kind) {
        case StatementKind::List:
            for (const auto* child : stmt.as<StatementList>().list) {
                if (child)
                    must = flow(*child, std::move(must));
            }
            return must;
        case StatementKind::Block:
            return flow(stmt.as<BlockStatement>().body, std::move(must));
        case StatementKind::Timed:
            return flow(stmt.as<TimedStatement>().stmt, std::move(must));
        case StatementKind::VariableDeclaration:
            return must;
        case StatementKind::Conditional:
            return flowConditional(stmt.as<ConditionalStatement>(), std::move(must), false);
        case StatementKind::Case: {
            const auto& caseStmt = stmt.as<CaseStatement>();
            if (caseStmt.condition != CaseStatementCondition::Inside) {
                if (constantOf(caseStmt.expr)) {
                    EvalContext context(context_);
                    const auto [branch, known] = caseStmt.getKnownBranch(context);
                    if (known)
                        return branch ? flow(*branch, std::move(must)) : must;
                }
            }
            std::optional<BitMap> merged;
            auto merge = [&](BitMap branch) { merged = merged ? intersect(*merged, branch) : std::move(branch); };
            for (const auto& item : caseStmt.items)
                merge(item.stmt ? flow(*item.stmt, must) : must);
            if (caseStmt.defaultCase)
                merge(flow(*caseStmt.defaultCase, must));
            if (!caseIsFull(caseStmt))
                merge(must);
            return merged ? std::move(*merged) : must;
        }
        case StatementKind::ForLoop:
            return flow(stmt.as<ForLoopStatement>().body, std::move(must));
        case StatementKind::RepeatLoop:
            return flow(stmt.as<RepeatLoopStatement>().body, std::move(must));
        case StatementKind::WhileLoop:
            return flow(stmt.as<WhileLoopStatement>().body, std::move(must));
        case StatementKind::DoWhileLoop:
            return flow(stmt.as<DoWhileLoopStatement>().body, std::move(must));
        case StatementKind::ForeachLoop:
            return flow(stmt.as<ForeachLoopStatement>().body, std::move(must));
        case StatementKind::ForeverLoop:
            return flow(stmt.as<ForeverLoopStatement>().body, std::move(must));
        default:
            // Leaf statements and anything unmodelled: writes are treated as
            // unconditional, which can only hide a latch, never invent one.
            for (const auto& access : accessesOf(stmt)) {
                if (!access.write)
                    continue;
                markBits(must, access.slice);
                markBits(may, access.slice);
                firstWrite.try_emplace(access.slice.sym, access.location);
            }
            return must;
        }
    }

private:
    const Symbol& context_;

    // `unique if` / `priority if` asserts that some branch of the whole
    // else-if series is taken (IEEE 1800 12.4.2), so the final missing else
    // of the chain does not leave a path without an assignment.
    BitMap flowConditional(const ConditionalStatement& conditional, BitMap must, bool fullChain) {
        if (conditional.conditions.size() == 1 && !conditional.conditions.front().pattern) {
            if (const auto value = constantOf(*conditional.conditions.front().expr)) {
                if (value->isTrue())
                    return flow(conditional.ifTrue, std::move(must));
                return conditional.ifFalse ? flow(*conditional.ifFalse, std::move(must)) : must;
            }
        }
        fullChain = fullChain || conditional.check == UniquePriorityCheck::Unique ||
                    conditional.check == UniquePriorityCheck::Priority;
        auto whenTrue = flow(conditional.ifTrue, must);
        if (conditional.ifFalse) {
            if (conditional.ifFalse->kind == StatementKind::Conditional)
                return intersect(whenTrue, flowConditional(conditional.ifFalse->as<ConditionalStatement>(),
                                                           std::move(must), fullChain));
            return intersect(whenTrue, flow(*conditional.ifFalse, std::move(must)));
        }
        if (fullChain)
            return whenTrue;
        return intersect(whenTrue, must);
    }
};

// ---- blocking analysis for always processes ------------------------------------

struct Blocks {
    bool must = false; // every path waits on time or an event
    bool may = false;  // some path waits
};

bool timingWaits(const TimingControl& timing) {
    if (timing.kind == TimingControlKind::Delay) {
        const auto value = constantOf(timing.as<DelayControl>().expr);
        if (!value)
            return true;
        if (value->isReal())
            return value->real() != 0.0;
        if (value->isInteger())
            return !value->integer().hasUnknown() && value->integer() != 0;
        return true;
    }
    return true;
}

bool callsTask(const Expression& expr) {
    bool found = false;
    auto visitor = makeVisitor([&](auto& self, const CallExpression& call) {
        if (!call.isSystemCall() && call.getSubroutineKind() == SubroutineKind::Task)
            found = true;
        self.visitDefault(call);
    });
    expr.visit(visitor);
    return found;
}

Blocks blocksOf(const Statement& stmt) {
    switch (stmt.kind) {
    case StatementKind::List: {
        Blocks result;
        for (const auto* child : stmt.as<StatementList>().list) {
            if (!child)
                continue;
            const auto inner = blocksOf(*child);
            result.must = result.must || inner.must;
            result.may = result.may || inner.may;
        }
        return result;
    }
    case StatementKind::Block: {
        const auto& block = stmt.as<BlockStatement>();
        if (block.blockKind != StatementBlockKind::Sequential)
            return {true, true}; // fork/join: not modelled
        return blocksOf(block.body);
    }
    case StatementKind::Timed: {
        const auto& timed = stmt.as<TimedStatement>();
        auto inner = blocksOf(timed.stmt);
        if (timingWaits(timed.timing))
            return {true, true};
        return inner;
    }
    case StatementKind::ExpressionStatement: {
        const auto& expr = stmt.as<ExpressionStatement>().expr;
        if (expr.kind == EK::Assignment) {
            const auto* timing = expr.as<AssignmentExpression>().timingControl;
            if (timing && timingWaits(*timing) && !expr.as<AssignmentExpression>().isNonBlocking())
                return {true, true};
        }
        if (callsTask(expr))
            return {true, true}; // tasks may consume time
        return {};
    }
    case StatementKind::Conditional: {
        const auto& conditional = stmt.as<ConditionalStatement>();
        const auto whenTrue = blocksOf(conditional.ifTrue);
        const auto whenFalse = conditional.ifFalse ? blocksOf(*conditional.ifFalse) : Blocks{};
        return {whenTrue.must && whenFalse.must, whenTrue.may || whenFalse.may};
    }
    case StatementKind::Case: {
        const auto& caseStmt = stmt.as<CaseStatement>();
        Blocks result{true, false};
        for (const auto& item : caseStmt.items) {
            const auto inner = item.stmt ? blocksOf(*item.stmt) : Blocks{};
            result.must = result.must && inner.must;
            result.may = result.may || inner.may;
        }
        const auto fallback = caseStmt.defaultCase ? blocksOf(*caseStmt.defaultCase) : Blocks{};
        result.must = result.must && fallback.must;
        result.may = result.may || fallback.may;
        return result;
    }
    case StatementKind::ForLoop:
    case StatementKind::RepeatLoop:
    case StatementKind::WhileLoop:
    case StatementKind::DoWhileLoop:
    case StatementKind::ForeachLoop:
    case StatementKind::ForeverLoop: {
        // A loop whose body waits is assumed to run at least once.
        const Statement* body = nullptr;
        switch (stmt.kind) {
        case StatementKind::ForLoop:
            body = &stmt.as<ForLoopStatement>().body;
            break;
        case StatementKind::RepeatLoop:
            body = &stmt.as<RepeatLoopStatement>().body;
            break;
        case StatementKind::WhileLoop:
            body = &stmt.as<WhileLoopStatement>().body;
            break;
        case StatementKind::DoWhileLoop:
            body = &stmt.as<DoWhileLoopStatement>().body;
            break;
        case StatementKind::ForeachLoop:
            body = &stmt.as<ForeachLoopStatement>().body;
            break;
        default:
            body = &stmt.as<ForeverLoopStatement>().body;
            break;
        }
        const auto inner = blocksOf(*body);
        return {inner.may, inner.may};
    }
    case StatementKind::Empty:
    case StatementKind::VariableDeclaration:
    case StatementKind::ImmediateAssertion:
    case StatementKind::Return:
    case StatementKind::Break:
    case StatementKind::Continue:
        return {};
    default:
        return {true, true}; // wait, event triggers, disable, ...: not modelled
    }
}

bool containsEventControl(const Statement& stmt) {
    bool found = false;
    auto visitor = makeVisitor(
        [&](auto& self, const TimedStatement& timed) {
            if (isEventControl(timed.timing))
                found = true;
            self.visitDefault(timed);
        },
        [&](auto&, const WaitStatement&) { found = true; });
    stmt.visit(visitor);
    return found;
}

// True when a task body (or a task it calls) waits on time or an event.
bool taskHasTiming(const SubroutineSymbol& task, int depth = 0) {
    if (depth > 8)
        return false;
    bool found = false;
    auto visitor = makeVisitor(
        [&](auto& self, const TimedStatement& timed) {
            found = true;
            self.visitDefault(timed);
        },
        [&](auto&, const WaitStatement&) { found = true; },
        [&](auto& self, const AssignmentExpression& assign) {
            if (assign.timingControl)
                found = true;
            self.visitDefault(assign);
        },
        [&](auto& self, const CallExpression& call) {
            if (!call.isSystemCall() && call.getSubroutineKind() == SubroutineKind::Task) {
                if (const auto* const* callee = std::get_if<const SubroutineSymbol*>(&call.subroutine);
                    callee && *callee && *callee != &task && taskHasTiming(**callee, depth + 1))
                    found = true;
            }
            self.visitDefault(call);
        });
    task.getBody().visit(visitor);
    return found;
}

// ---- event lists ------------------------------------------------------------------

struct EventList {
    const TimingControl* timing = nullptr;
    std::vector<const SignalEventControl*> events;
    bool implicit = false;
    bool complex = false; // contains an event form we do not model
};

void flattenEvents(const TimingControl& timing, EventList& out) {
    if (timing.kind == TimingControlKind::SignalEvent) {
        out.events.push_back(&timing.as<SignalEventControl>());
    } else if (timing.kind == TimingControlKind::EventList) {
        for (const auto* event : timing.as<EventListControl>().events) {
            if (event)
                flattenEvents(*event, out);
        }
    } else if (timing.kind == TimingControlKind::ImplicitEvent) {
        out.implicit = true;
    } else {
        out.complex = true;
    }
}

std::optional<EventList> eventListOf(const ProceduralBlockSymbol& block) {
    const auto& body = block.getBody();
    if (body.kind != StatementKind::Timed)
        return std::nullopt;
    const auto& timing = body.as<TimedStatement>().timing;
    if (!isEventControl(timing))
        return std::nullopt;
    EventList list;
    list.timing = &timing;
    flattenEvents(timing, list);
    return list;
}

// ---- the linter ---------------------------------------------------------------------

class ProceduralLinter {
public:
    void visitInstance(const InstanceSymbol& instance, const std::string& path) { visitScope(instance.body, path); }

    std::vector<Issue> finish() {
        checkFlopInitializers();
        std::stable_sort(issues_.begin(), issues_.end(), [](const Issue& a, const Issue& b) {
            return std::tie(a.ruleId, a.port.instancePath, a.port.portName) <
                   std::tie(b.ruleId, b.port.instancePath, b.port.portName);
        });
        return std::move(issues_);
    }

private:
    std::vector<Issue> issues_;
    std::set<std::tuple<std::string, std::string, uint32_t, uint64_t>> reported_;
    std::unordered_map<const ValueSymbol*, std::string> clockedTargets_;
    std::vector<std::pair<const VariableSymbol*, std::string>> initialized_;
    const ProceduralBlockSymbol* block_ = nullptr;

    void report(const std::string& rule, const std::string& scope, const std::string& name,
                slang::SourceLocation location, std::string detail) {
        const uint32_t buffer = location.valid() ? location.buffer().getId() : 0;
        const uint64_t offset = location.valid() ? location.offset() : 0;
        if (!reported_.emplace(rule, name, buffer, offset).second)
            return;
        issues_.push_back(makeLintIssue(rule, scope, name, location, std::move(detail)));
    }

    void visitScope(const Scope& scope, const std::string& path) {
        std::vector<const ProceduralBlockSymbol*> blocks;
        for (const auto& member : scope.members()) {
            switch (member.kind) {
            case SymbolKind::ProceduralBlock:
                blocks.push_back(&member.as<ProceduralBlockSymbol>());
                visitBlock(member.as<ProceduralBlockSymbol>(), path);
                break;
            case SymbolKind::ContinuousAssign: {
                const auto& assign = member.as<ContinuousAssignSymbol>();
                if (const auto* delay = assign.getDelay())
                    report("delay-ignored", path, "assign", delay->sourceRange.start(),
                           "delay on a continuous assignment is ignored by synthesis; the netlist has no such "
                           "delay (simulation/synthesis mismatch)");
                gEvalScope = &assign;
                checkExpressionTree(assign.getAssignment(), path);
                break;
            }
            case SymbolKind::Net: {
                const auto& net = member.as<NetSymbol>();
                if (const auto* delay = net.getDelay())
                    report("delay-ignored", path, std::string(net.name), delay->sourceRange.start(),
                           fmt::format("net delay on '{}' is ignored by synthesis (simulation/synthesis mismatch)",
                                       net.name));
                break;
            }
            case SymbolKind::Variable: {
                const auto& var = member.as<VariableSymbol>();
                if (var.getInitializer() && !var.flags.has(VariableFlags::Const))
                    initialized_.emplace_back(&var, path);
                break;
            }
            case SymbolKind::Subroutine:
                visitSubroutine(member.as<SubroutineSymbol>(), path);
                break;
            case SymbolKind::Instance: {
                const auto& child = member.as<InstanceSymbol>();
                visitInstance(child, path + "." + std::string(child.name));
                break;
            }
            case SymbolKind::InstanceArray:
                for (const auto* element : member.as<InstanceArraySymbol>().elements) {
                    if (element && element->kind == SymbolKind::Instance)
                        visitInstance(element->as<InstanceSymbol>(), element->getHierarchicalPath());
                }
                break;
            case SymbolKind::GenerateBlock: {
                const auto& block = member.as<GenerateBlockSymbol>();
                if (!block.isUninstantiated)
                    visitScope(block, path + "." + std::string(block.name));
                break;
            }
            case SymbolKind::GenerateBlockArray: {
                const auto& array = member.as<GenerateBlockArraySymbol>();
                for (const auto* entry : array.entries) {
                    if (entry && !entry->isUninstantiated)
                        visitScope(*entry, path + "." + std::string(array.name) + "[" +
                                               (entry->arrayIndex ? entry->arrayIndex->toString()
                                                                  : std::to_string(entry->constructIndex)) +
                                               "]");
                }
                break;
            }
            default:
                break;
            }
        }
        checkFsms(blocks, path);
    }

    // ---- per-block rules ----------------------------------------------------------

    void visitBlock(const ProceduralBlockSymbol& block, const std::string& path) {
        block_ = &block;
        gEvalScope = &block;
        const auto kind = block.procedureKind;
        const auto& body = block.getBody();
        if (kind == ProceduralBlockKind::Initial) {
            checkInitial(block, path);
        } else if (kind != ProceduralBlockKind::Final) {
            const auto blockKind = classify(block);
            checkStatementTree(body, path, blockKind, kind);
            checkEventList(block, path);
            if (kind == ProceduralBlockKind::Always)
                checkAlwaysTiming(block, path);
            if (blockKind == BlockKind::Combinational && kind == ProceduralBlockKind::Always)
                checkLatches(block, path);
            if (blockKind == BlockKind::Combinational)
                checkReadBeforeWrite(block, path);
            checkOverrides(body, path);
            if (blockKind == BlockKind::Clocked) {
                for (const auto& access : accessesOf(body)) {
                    if (access.write && isDesignSignal(*access.slice.sym))
                        clockedTargets_.try_emplace(access.slice.sym, path);
                }
            }
        }
        block_ = nullptr;
    }

    void visitSubroutine(const SubroutineSymbol& subroutine, const std::string& path) {
        gEvalScope = &subroutine;
        // Case-label and operator rules only; loop bounds may depend on arguments.
        auto visitor = makeVisitor(
            [&](auto& self, const CaseStatement& caseStmt) {
                checkCase(caseStmt, path);
                self.visitDefault(caseStmt);
            },
            [&](auto& self, const BinaryExpression& binary) {
                checkCaseEquality(binary, path);
                self.visitDefault(binary);
            },
            [&](auto&, const ImmediateAssertionStatement&) {}, [&](auto&, const ConcurrentAssertionStatement&) {});
        subroutine.getBody().visit(visitor);
    }

    void checkExpressionTree(const Expression& expr, const std::string& path) {
        auto visitor = makeVisitor([&](auto& self, const BinaryExpression& binary) {
            checkCaseEquality(binary, path);
            self.visitDefault(binary);
        });
        expr.visit(visitor);
    }

    void checkCaseEquality(const BinaryExpression& binary, const std::string& path) {
        if (binary.op != BinaryOperator::CaseEquality && binary.op != BinaryOperator::CaseInequality)
            return;
        if (constantOf(binary))
            return;
        report("case-equality", path,
               binary.op == BinaryOperator::CaseEquality ? "===" : "!==", binary.sourceRange.start(),
               "case equality (===/!==) compares X/Z literally in simulation but synthesizes as ==/!=, so "
               "simulation and the netlist can disagree");
    }

    void checkCase(const CaseStatement& caseStmt, const std::string& path) {
        if (caseStmt.condition == CaseStatementCondition::WildcardXOrZ)
            report("casex", path, "casex", caseStmt.sourceRange.start(),
                   "casex treats X and Z in the selector as wildcards, so an unknown selector silently matches "
                   "an item in simulation (use casez or case inside)");
        if (caseStmt.condition == CaseStatementCondition::WildcardJustZ)
            report("casez", path, "casez", caseStmt.sourceRange.start(),
                   "casez treats Z in the selector as a wildcard, so a floating selector silently matches an "
                   "item in simulation (use case inside)");
        const auto& selector = stripImplicit(caseStmt.expr);
        if (!selector.type || !selector.type->isIntegral() || caseStmt.condition == CaseStatementCondition::Inside)
            return;
        const auto selectorWidth = selector.type->getBitWidth();
        for (const auto& item : caseStmt.items) {
            for (const auto* itemExpr : item.expressions) {
                const auto& label = stripImplicit(*itemExpr);
                if (label.kind != EK::IntegerLiteral || label.as<IntegerLiteral>().isDeclaredUnsized || !label.type)
                    continue;
                const auto labelWidth = label.type->getBitWidth();
                if (labelWidth == selectorWidth)
                    continue;
                report("case-item-width", path, "case", label.sourceRange.start(),
                       fmt::format("case item is {} bits wide but the case selector is {} bits; the label is "
                                   "{} before comparison",
                                   labelWidth, selectorWidth,
                                   labelWidth > selectorWidth ? "compared against a zero-extended selector, "
                                                                "so high label bits can never match"
                                                              : "zero-extended"));
            }
        }
    }

    void checkStatementTree(const Statement& body, const std::string& path, BlockKind blockKind,
                            ProceduralBlockKind kind) {
        std::unordered_set<const ValueSymbol*> loopVars;
        auto visitor = makeVisitor(
            [&](auto& self, const TimedStatement& timed) {
                if (isDelay(timed.timing))
                    report("delay-ignored", path, "#", timed.timing.sourceRange.start(),
                           "procedural delay in RTL is ignored by synthesis (simulation/synthesis mismatch)");
                self.visitDefault(timed);
            },
            [&](auto& self, const AssignmentExpression& assign) {
                if (assign.timingControl && isDelay(*assign.timingControl))
                    report("delay-ignored", path, "#", assign.timingControl->sourceRange.start(),
                           fmt::format("intra-assignment delay on a {} assignment is ignored by synthesis "
                                       "(simulation/synthesis mismatch)",
                                       assign.isNonBlocking() ? "nonblocking" : "blocking"));
                if (kind == ProceduralBlockKind::AlwaysLatch && !assign.isNonBlocking() && !assign.isLValueArg()) {
                    if (auto slice = resolveSlice(assign.left()); slice && isDesignSignal(*slice->sym))
                        report("blocking-in-latch", path, std::string(slice->sym->name), assign.sourceRange.start(),
                               fmt::format("blocking assignment to latch '{}' in always_latch; use '<='",
                                           slice->sym->name));
                }
                self.visitDefault(assign);
            },
            [&](auto& self, const UnaryExpression& unary) {
                if (blockKind == BlockKind::Clocked && isIncDec(unary.op)) {
                    if (auto slice = resolveSlice(unary.operand());
                        slice && isDesignSignal(*slice->sym) && !loopVars.contains(slice->sym))
                        report("incdec-in-ff", path, std::string(slice->sym->name), unary.sourceRange.start(),
                               fmt::format("'++'/'--' on '{}' in a clocked block is a blocking update of a "
                                           "flop; use '{} <= {} +/- 1'",
                                           slice->sym->name, slice->sym->name, slice->sym->name));
                }
                self.visitDefault(unary);
            },
            [&](auto& self, const BinaryExpression& binary) {
                checkCaseEquality(binary, path);
                self.visitDefault(binary);
            },
            [&](auto& self, const CallExpression& call) {
                if (!call.isSystemCall() && call.getSubroutineKind() == SubroutineKind::Task) {
                    if (const auto* const* task = std::get_if<const SubroutineSymbol*>(&call.subroutine);
                        task && *task && taskHasTiming(**task))
                        report("task-timing-in-rtl", path, std::string((*task)->name), call.sourceRange.start(),
                               fmt::format("task '{}' contains timing or event controls and is called from RTL; "
                                           "synthesis cannot implement it",
                                           (*task)->name));
                }
                self.visitDefault(call);
            },
            [&](auto& self, const CaseStatement& caseStmt) {
                checkCase(caseStmt, path);
                self.visitDefault(caseStmt);
            },
            [&](auto& self, const ForLoopStatement& loop) {
                const auto vars = checkLoop(loop, path);
                loopVars.insert(vars.begin(), vars.end());
                self.visitDefault(loop);
            },
            [&](auto&, const ImmediateAssertionStatement&) {}, [&](auto&, const ConcurrentAssertionStatement&) {});
        body.visit(visitor);
    }

    std::vector<const ValueSymbol*> checkLoop(const ForLoopStatement& loop, const std::string& path) {
        std::vector<const ValueSymbol*> vars;
        for (const auto* var : loop.loopVars)
            vars.push_back(var);
        for (const auto* init : loop.initializers) {
            if (init->kind != EK::Assignment)
                continue;
            if (auto slice = resolveSlice(init->as<AssignmentExpression>().left());
                slice && slice->sym->kind == SymbolKind::Variable) {
                vars.push_back(slice->sym);
                report("loop-variable-outside", path, std::string(slice->sym->name), init->sourceRange.start(),
                       fmt::format("for-loop variable '{}' is declared outside the loop header, so it is "
                                   "static and shared with other code; declare it as 'for (int {} = ...'",
                                   slice->sym->name, slice->sym->name));
            }
        }
        for (const auto* var : vars) {
            const auto& type = var->getType();
            if (type.isIntegral() && type.getBitWidth() < 32)
                report("loop-index-type", path, std::string(var->name), loop.sourceRange.start(),
                       fmt::format("for-loop index '{}' is a {}-bit '{}' rather than an int/integer; the "
                                   "index can wrap before the bound is reached",
                                   var->name, type.getBitWidth(), type.toString()));
        }
        auto isLoopVar = [&](const ValueSymbol* symbol) {
            return std::find(vars.begin(), vars.end(), symbol) != vars.end();
        };
        if (loop.stopExpr && !constantOf(*loop.stopExpr)) {
            // System calls such as $bits(sig) or $size(arr) are elaboration constants.
            const ValueSymbol* bound = nullptr;
            auto visitor = makeVisitor(
                [&](auto& self, const CallExpression& call) {
                    if (!call.isSystemCall())
                        self.visitDefault(call);
                },
                [&](auto&, const NamedValueExpression& named) {
                    if (!bound && !isLoopVar(&named.symbol) && isDesignSignal(named.symbol))
                        bound = &named.symbol;
                });
            loop.stopExpr->visit(visitor);
            if (bound)
                report("loop-bound-nonconst", path, std::string(bound->name), loop.stopExpr->sourceRange.start(),
                       fmt::format("for-loop bound depends on signal '{}', so the loop cannot be statically "
                                   "unrolled by synthesis",
                                   bound->name));
        }
        for (const auto& access : accessesOf(loop.body)) {
            if (access.write && isLoopVar(access.slice.sym))
                report("loop-var-modified", path, std::string(access.slice.sym->name), access.location,
                       fmt::format("for-loop variable '{}' is assigned inside the loop body, so the trip count "
                                   "is not static",
                                   access.slice.sym->name));
        }
        return vars;
    }

    void checkInitial(const ProceduralBlockSymbol& block, const std::string& path) {
        bool writesDesign = false;
        for (const auto& access : accessesOf(block.getBody())) {
            if (access.write && isDesignSignal(*access.slice.sym))
                writesDesign = true;
        }
        if (writesDesign)
            report("initial-block", path, "initial", block.location,
                   "initial block assigns design signals; synthesis ignores it, so the netlist powers up "
                   "differently from simulation (use a reset)");
        auto visitor = makeVisitor([&](auto& self, const AssignmentExpression& assign) {
            if (assign.isNonBlocking())
                report("nonblocking-in-initial", path, "initial", assign.sourceRange.start(),
                       "nonblocking assignment in an initial block races with time-0 processes; use '='");
            self.visitDefault(assign);
        });
        block.getBody().visit(visitor);
    }

    void checkEventList(const ProceduralBlockSymbol& block, const std::string& path) {
        const auto list = eventListOf(block);
        if (!list)
            return;
        const auto& stmt = block.getBody().as<TimedStatement>().stmt;
        const auto accesses = accessesOf(stmt);
        std::unordered_set<const ValueSymbol*> writtenSyms, anyRead;
        std::vector<Slice> readSlices;
        for (const auto& access : accesses) {
            if (access.write)
                writtenSyms.insert(access.slice.sym);
            else {
                anyRead.insert(access.slice.sym);
                if (!isLocalVariable(*access.slice.sym))
                    readSlices.push_back(access.slice);
            }
        }
        // Reads hidden in called function bodies or assertions still make a
        // listed signal necessary.
        for (const auto& access : accessesOf(stmt, true)) {
            if (!access.write)
                anyRead.insert(access.slice.sym);
        }
        if (list->implicit) {
            if (block.procedureKind == ProceduralBlockKind::Always && anyRead.empty() && !list->complex &&
                list->events.empty())
                report("sensitivity-empty", path, "always", block.location,
                       "always @* reads no nets or variables, so its sensitivity list is empty and the block "
                       "never executes in simulation (use always_comb)");
            return;
        }
        if (list->complex)
            return;
        size_t edges = 0;
        std::vector<std::pair<const ValueSymbol*, const SignalEventControl*>> listed;
        std::unordered_map<const ValueSymbol*, std::vector<Slice>> listedBits;
        bool resolved = true;
        for (const auto* event : list->events) {
            if (event->edge != EdgeKind::None)
                ++edges;
            auto slice = resolveSlice(event->expr);
            if (!slice || !isSignal(*slice->sym))
                resolved = false;
            else {
                listed.emplace_back(slice->sym, event);
                listedBits[slice->sym].push_back(*slice);
            }
        }
        const size_t levels = list->events.size() - edges;
        if ((edges && levels) || (block.procedureKind == ProceduralBlockKind::AlwaysFF && levels)) {
            for (const auto* event : list->events) {
                if (event->edge == EdgeKind::None) {
                    report("mixed-edge-level", path, "always", event->sourceRange.start(),
                           edges ? "event list mixes edge-triggered and level-sensitive events; synthesis "
                                   "cannot build such a flop"
                                 : "always_ff event list contains a level-sensitive event; flops need "
                                   "posedge/negedge events");
                    break;
                }
            }
        }
        for (const auto& [symbol, event] : listed) {
            if (writtenSyms.contains(symbol))
                report("sensitivity-assigned", path, std::string(symbol->name), event->sourceRange.start(),
                       fmt::format("'{}' is in the sensitivity list and also assigned inside the same block, so "
                                   "the block retriggers itself",
                                   symbol->name));
        }
        if (edges || !resolved || block.procedureKind != ProceduralBlockKind::Always)
            return;
        // A read is covered only when every bit it reads is listed: `@(a[0])`
        // does not cover a read of a[1].
        auto covered = [&](const Slice& read) {
            const auto it = listedBits.find(read.sym);
            if (it == listedBits.end())
                return false;
            for (uint32_t bit = read.lo; bit <= read.hi; ++bit) {
                const auto hit = std::find_if(it->second.begin(), it->second.end(),
                                              [&](const Slice& s) { return s.lo <= bit && bit <= s.hi; });
                if (hit == it->second.end())
                    return false;
                bit = hit->hi; // skip the rest of this listed range
                if (bit >= read.hi)
                    break;
            }
            return true;
        };
        std::set<std::string> missing;
        for (const auto& read : readSlices) {
            if (!writtenSyms.contains(read.sym) && !covered(read))
                missing.insert(std::string(read.sym->name));
        }
        for (const auto& name : missing)
            report("sensitivity-missing", path, name, list->timing->sourceRange.start(),
                   fmt::format("'{}' is read in the block but missing from its sensitivity list "
                               "(simulation/synthesis mismatch; use always_comb or @*)",
                               name));
        for (const auto& [symbol, event] : listed) {
            if (!anyRead.contains(symbol) && !writtenSyms.contains(symbol))
                report("sensitivity-unread", path, std::string(symbol->name), event->sourceRange.start(),
                       fmt::format("'{}' is in the sensitivity list but never read in the block", symbol->name));
        }
    }

    void checkAlwaysTiming(const ProceduralBlockSymbol& block, const std::string& path) {
        const auto& body = block.getBody();
        const auto blocks = blocksOf(body);
        if (!blocks.may)
            report("always-no-delay", path, "always", block.location,
                   "always block never waits on time or an event, so it loops forever at one simulation "
                   "time (zero-delay infinite loop)");
        else if (!blocks.must)
            report("always-no-delay", path, "always", block.location,
                   "always block has a path that neither delays nor waits on an event, so simulation can "
                   "loop forever at one time step");
        if (!containsEventControl(body))
            report("always-no-event-control", path, "always", block.location,
                   "always block has no event control (sensitivity list); it is driven only by delays and "
                   "is not synthesizable RTL");
    }

    void checkLatches(const ProceduralBlockSymbol& block, const std::string& path) {
        AssignFlow flow(block);
        const auto must = flow.flow(block.getBody(), {});
        std::vector<std::pair<std::string, slang::SourceLocation>> latches;
        for (const auto& [symbol, bits] : flow.may) {
            if (!isDesignSignal(*symbol) || symbol->kind != SymbolKind::Variable)
                continue;
            const auto it = must.find(symbol);
            bool partial = false;
            for (size_t i = 0; i < bits.size() && !partial; ++i) {
                if (bits[i] && (it == must.end() || i >= it->second.size() || !it->second[i]))
                    partial = true;
            }
            if (partial)
                latches.emplace_back(std::string(symbol->name), flow.firstWrite[symbol]);
        }
        std::sort(latches.begin(), latches.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [name, location] : latches)
            report("latch-inferred", path, name, location,
                   fmt::format("'{}' is not assigned on every path through this combinational always block, "
                               "so synthesis infers a latch",
                               name));
    }

    void checkReadBeforeWrite(const ProceduralBlockSymbol& block, const std::string& path) {
        const auto accesses = accessesOf(block.getBody());
        std::unordered_map<const ValueSymbol*, uint32_t> firstWrite;
        for (const auto& access : accesses) {
            if (access.write)
                firstWrite.try_emplace(access.slice.sym, access.stmt);
        }
        std::unordered_set<const ValueSymbol*> done;
        for (const auto& access : accesses) {
            if (access.write || done.contains(access.slice.sym))
                continue;
            const auto it = firstWrite.find(access.slice.sym);
            if (it == firstWrite.end() || it->second <= access.stmt)
                continue;
            const bool laterOverlap = std::any_of(accesses.begin(), accesses.end(), [&](const Access& other) {
                return other.write && other.stmt > access.stmt && overlaps(other.slice, access.slice);
            });
            if (!laterOverlap)
                continue;
            done.insert(access.slice.sym);
            report("comb-read-before-write", path, std::string(access.slice.sym->name), access.location,
                   fmt::format("'{}' is read before it is assigned in this combinational block, so the read "
                               "sees a stale value (simulation/synthesis mismatch)",
                               access.slice.sym->name));
        }
    }

    // Unconditional assignment that fully overrides an earlier, unread one.
    void checkOverrides(const Statement& stmt, const std::string& path) {
        std::vector<const Statement*> sequence;
        const Statement* node = &stmt;
        while (node->kind == StatementKind::Block || node->kind == StatementKind::Timed) {
            if (node->kind == StatementKind::Block) {
                if (node->as<BlockStatement>().blockKind != StatementBlockKind::Sequential)
                    return;
                node = &node->as<BlockStatement>().body;
            } else {
                node = &node->as<TimedStatement>().stmt;
            }
        }
        if (node->kind == StatementKind::List) {
            for (const auto* child : node->as<StatementList>().list) {
                if (child)
                    sequence.push_back(child);
            }
        } else {
            sequence.push_back(node);
        }
        struct Pending {
            Slice slice;
            bool nonBlocking;
        };
        std::vector<Pending> pending;
        for (const auto* child : sequence) {
            const bool simple = child->kind == StatementKind::ExpressionStatement &&
                                child->as<ExpressionStatement>().expr.kind == EK::Assignment;
            if (!simple) {
                // Nested sequences are checked on their own.
                switch (child->kind) {
                case StatementKind::Block:
                case StatementKind::List:
                    checkOverrides(*child, path);
                    break;
                case StatementKind::Conditional: {
                    const auto& conditional = child->as<ConditionalStatement>();
                    std::optional<slang::ConstantValue> value;
                    if (conditional.conditions.size() == 1 && !conditional.conditions.front().pattern)
                        value = constantOf(*conditional.conditions.front().expr);
                    if (!value || value->isTrue())
                        checkOverrides(conditional.ifTrue, path);
                    if (conditional.ifFalse && (!value || !value->isTrue()))
                        checkOverrides(*conditional.ifFalse, path);
                    break;
                }
                case StatementKind::Case: {
                    const auto& caseStmt = child->as<CaseStatement>();
                    for (const auto& item : caseStmt.items) {
                        if (item.stmt)
                            checkOverrides(*item.stmt, path);
                    }
                    if (caseStmt.defaultCase)
                        checkOverrides(*caseStmt.defaultCase, path);
                    break;
                }
                default:
                    break;
                }
                if (blocksOf(*child).may || child->kind == StatementKind::Timed) {
                    pending.clear(); // time passes: earlier values are observable
                    continue;
                }
                const auto accesses = accessesOf(*child, true);
                std::unordered_set<const ValueSymbol*> readHere;
                for (const auto& access : accesses) {
                    if (access.write)
                        continue;
                    readHere.insert(access.slice.sym);
                    std::erase_if(pending,
                                  [&](const Pending& p) { return !p.nonBlocking && overlaps(p.slice, access.slice); });
                }
                for (const auto& access : accesses) {
                    if (access.write && !readHere.contains(access.slice.sym) && !isLocalVariable(*access.slice.sym))
                        pending.push_back({access.slice, access.nonBlocking});
                }
                continue;
            }
            const auto& assign = child->as<ExpressionStatement>().expr.as<AssignmentExpression>();
            const auto accesses = accessesOf(assign, true);
            for (const auto& access : accesses) {
                if (!access.write)
                    std::erase_if(pending,
                                  [&](const Pending& p) { return !p.nonBlocking && overlaps(p.slice, access.slice); });
            }
            // Only a target whose bits resolve exactly can prove an override.
            const auto exact = resolveSlice(assign.left());
            const bool precise = exact && assign.left().type && exact->width() == bitstreamWidth(*assign.left().type) &&
                                 !assign.timingControl && !assign.isCompound();
            // A fill literal ('0, '1) is a deliberate default, not a dead store.
            const bool fill = stripImplicit(assign.right()).kind == EK::UnbasedUnsizedIntegerLiteral;
            for (const auto& access : accesses) {
                if (!access.write || isLocalVariable(*access.slice.sym))
                    continue;
                if (precise) {
                    const bool overrides = std::any_of(pending.begin(), pending.end(), [&](const Pending& p) {
                        return p.nonBlocking == assign.isNonBlocking() && p.slice.sym == access.slice.sym &&
                               access.slice.lo <= p.slice.lo && p.slice.hi <= access.slice.hi;
                    });
                    if (overrides)
                        report("overridden-assignment", path, std::string(access.slice.sym->name),
                               assign.sourceRange.start(),
                               fmt::format("unconditional assignment to '{}' overrides earlier assignments in the "
                                           "same block before they are read; the earlier ones are dead",
                                           access.slice.sym->name));
                    std::erase_if(pending, [&](const Pending& p) {
                        return p.slice.sym == access.slice.sym && access.slice.lo <= p.slice.lo &&
                               p.slice.hi <= access.slice.hi;
                    });
                }
                if (!fill)
                    pending.push_back({access.slice, assign.isNonBlocking()});
            }
        }
    }

    // ---- flops relying on declaration initializers -------------------------------

    void checkFlopInitializers() {
        for (const auto& [var, path] : initialized_) {
            if (!clockedTargets_.contains(var))
                continue;
            report("flop-init-value", path, std::string(var->name), var->location,
                   fmt::format("flop '{}' relies on a declaration initializer for its power-up value; ASIC "
                               "synthesis ignores it (use a reset)",
                               var->name));
        }
    }

    // ---- FSM state graph -----------------------------------------------------------

    static std::optional<uint64_t> enumKey(const slang::ConstantValue& value) {
        if (!value.isInteger() || value.integer().hasUnknown() || value.integer().getBitWidth() > 64)
            return std::nullopt;
        return value.integer().as<uint64_t>();
    }

    static bool isEnumVar(const ValueSymbol& symbol) {
        return symbol.kind == SymbolKind::Variable && symbol.getType().getCanonicalType().kind == SymbolKind::EnumType;
    }

    struct FsmGraph {
        std::map<uint64_t, std::set<uint64_t>> edges;    // from -> to (self edges dropped)
        std::map<uint64_t, slang::SourceLocation> items; // states handled by a case item
        std::set<uint64_t> fromAll;                      // targets reachable from any state
        std::set<uint64_t> recovery;                     // targets of a default branch on the state
        bool unknown = false;
    };

    // Collects constant targets of an assignment RHS; false when not constant.
    static bool targetsOf(const Expression& rhs, const ValueSymbol& state, std::vector<uint64_t>& out, bool& hold) {
        const auto& expr = stripImplicit(rhs);
        if (const auto constant = constantOf(expr)) {
            auto key = enumKey(*constant);
            if (!key)
                return false;
            out.push_back(*key);
            return true;
        }
        if (expr.kind == EK::NamedValue && &expr.as<NamedValueExpression>().symbol == &state) {
            hold = true;
            return true;
        }
        if (expr.kind == EK::ConditionalOp) {
            const auto& cond = expr.as<ConditionalExpression>();
            return targetsOf(cond.left(), state, out, hold) && targetsOf(cond.right(), state, out, hold);
        }
        return false;
    }

    // Walks a block, recording transitions of `target` under `case (state)` contexts.
    static void collectTransitions(const Statement& stmt, const ValueSymbol& state, const ValueSymbol& target,
                                   const std::optional<std::set<uint64_t>>& context, const std::set<uint64_t>& all,
                                   FsmGraph& graph, bool recovery = false) {
        auto addEdges = [&](const Expression& rhs) {
            std::vector<uint64_t> targets;
            bool hold = false;
            if (!targetsOf(rhs, state, targets, hold)) {
                graph.unknown = true;
                return;
            }
            for (auto to : targets) {
                if (recovery)
                    graph.recovery.insert(to); // default branch: target of illegal encodings
                if (!context) {
                    graph.fromAll.insert(to);
                    continue;
                }
                for (auto from : *context) {
                    if (from != to)
                        graph.edges[from].insert(to);
                }
            }
        };
        switch (stmt.kind) {
        case StatementKind::List:
            for (const auto* child : stmt.as<StatementList>().list) {
                if (child)
                    collectTransitions(*child, state, target, context, all, graph, recovery);
            }
            return;
        case StatementKind::Block:
            collectTransitions(stmt.as<BlockStatement>().body, state, target, context, all, graph, recovery);
            return;
        case StatementKind::Timed:
            collectTransitions(stmt.as<TimedStatement>().stmt, state, target, context, all, graph, recovery);
            return;
        case StatementKind::ExpressionStatement: {
            const auto& expr = stmt.as<ExpressionStatement>().expr;
            if (expr.kind != EK::Assignment) {
                for (const auto& access : accessesOf(expr)) {
                    if (access.write && access.slice.sym == &target)
                        graph.unknown = true;
                }
                return;
            }
            const auto& assign = expr.as<AssignmentExpression>();
            auto slice = resolveSlice(assign.left());
            if (!slice || slice->sym != &target)
                return;
            if (assign.left().kind != EK::NamedValue || assign.isCompound()) {
                graph.unknown = true;
                return;
            }
            addEdges(assign.right());
            return;
        }
        case StatementKind::Conditional: {
            const auto& conditional = stmt.as<ConditionalStatement>();
            collectTransitions(conditional.ifTrue, state, target, context, all, graph, recovery);
            if (conditional.ifFalse)
                collectTransitions(*conditional.ifFalse, state, target, context, all, graph, recovery);
            return;
        }
        case StatementKind::Case: {
            const auto& caseStmt = stmt.as<CaseStatement>();
            const auto& selector = stripImplicit(caseStmt.expr);
            const bool onState = selector.kind == EK::NamedValue &&
                                 &selector.as<NamedValueExpression>().symbol == &state &&
                                 caseStmt.condition == CaseStatementCondition::Normal;
            std::set<uint64_t> labelled;
            for (const auto& item : caseStmt.items) {
                std::optional<std::set<uint64_t>> inner = context;
                if (onState) {
                    std::set<uint64_t> labels;
                    for (const auto* itemExpr : item.expressions) {
                        const auto constant = constantOf(*itemExpr);
                        auto key = constant ? enumKey(*constant) : std::nullopt;
                        if (!key) {
                            graph.unknown = true;
                            return;
                        }
                        labels.insert(*key);
                        labelled.insert(*key);
                        graph.items.try_emplace(*key, itemExpr->sourceRange.start());
                    }
                    inner = labels;
                }
                if (item.stmt)
                    collectTransitions(*item.stmt, state, target, inner, all, graph, recovery);
            }
            if (caseStmt.defaultCase) {
                std::optional<std::set<uint64_t>> inner = context;
                if (onState) {
                    std::set<uint64_t> rest;
                    for (auto value : all) {
                        if (!labelled.contains(value) && (!context || context->contains(value)))
                            rest.insert(value);
                    }
                    inner = rest;
                }
                collectTransitions(*caseStmt.defaultCase, state, target, inner, all, graph, recovery || onState);
            }
            return;
        }
        default:
            for (const auto& access : accessesOf(stmt)) {
                if (access.write && access.slice.sym == &target)
                    graph.unknown = true;
            }
            return;
        }
    }

    // Constant assignments to `state` outside any case on the state: reset values.
    static void collectResets(const Statement& stmt, const ValueSymbol& state, std::set<uint64_t>& resets) {
        switch (stmt.kind) {
        case StatementKind::List:
            for (const auto* child : stmt.as<StatementList>().list) {
                if (child)
                    collectResets(*child, state, resets);
            }
            return;
        case StatementKind::Block:
            collectResets(stmt.as<BlockStatement>().body, state, resets);
            return;
        case StatementKind::Timed:
            collectResets(stmt.as<TimedStatement>().stmt, state, resets);
            return;
        case StatementKind::Conditional:
            collectResets(stmt.as<ConditionalStatement>().ifTrue, state, resets);
            if (const auto* other = stmt.as<ConditionalStatement>().ifFalse)
                collectResets(*other, state, resets);
            return;
        case StatementKind::ExpressionStatement: {
            const auto& expr = stmt.as<ExpressionStatement>().expr;
            if (expr.kind != EK::Assignment)
                return;
            const auto& assign = expr.as<AssignmentExpression>();
            auto slice = resolveSlice(assign.left());
            if (!slice || slice->sym != &state)
                return;
            if (const auto constant = constantOf(stripImplicit(assign.right()))) {
                if (auto key = enumKey(*constant))
                    resets.insert(*key);
            }
            return;
        }
        default:
            return;
        }
    }

    static bool hasStateCase(const Statement& stmt, const ValueSymbol& state) {
        bool found = false;
        auto visitor = makeVisitor([&](auto& self, const CaseStatement& caseStmt) {
            const auto& selector = stripImplicit(caseStmt.expr);
            if (selector.kind == EK::NamedValue && &selector.as<NamedValueExpression>().symbol == &state)
                found = true;
            self.visitDefault(caseStmt);
        });
        stmt.visit(visitor);
        return found;
    }

    // The top-level `if (reset) ... else ...` of a clocked block whose true
    // branch only assigns constants to `state` and whose false branch holds
    // the case on the state; null when the block is not shaped like that.
    static const ConditionalStatement* resetSplit(const Statement& body, const ValueSymbol& state) {
        const Statement* node = &body;
        while (true) {
            if (node->kind == StatementKind::Timed)
                node = &node->as<TimedStatement>().stmt;
            else if (node->kind == StatementKind::Block)
                node = &node->as<BlockStatement>().body;
            else if (node->kind == StatementKind::List && node->as<StatementList>().list.size() == 1)
                node = node->as<StatementList>().list.front();
            else
                break;
        }
        if (node->kind != StatementKind::Conditional)
            return nullptr;
        const auto& conditional = node->as<ConditionalStatement>();
        if (!conditional.ifFalse || hasStateCase(conditional.ifTrue, state) ||
            !hasStateCase(*conditional.ifFalse, state))
            return nullptr;
        std::set<uint64_t> values;
        collectResets(conditional.ifTrue, state, values);
        FsmGraph probe;
        collectTransitions(conditional.ifTrue, state, state, std::nullopt, {}, probe);
        if (values.empty() || probe.unknown)
            return nullptr;
        return &conditional;
    }

    void checkFsms(const std::vector<const ProceduralBlockSymbol*>& blocks, const std::string& path) {
        // Writers per symbol in this scope.
        std::unordered_map<const ValueSymbol*, std::vector<const ProceduralBlockSymbol*>> writers;
        for (const auto* block : blocks) {
            if (block->procedureKind == ProceduralBlockKind::Initial ||
                block->procedureKind == ProceduralBlockKind::Final)
                continue;
            std::unordered_set<const ValueSymbol*> seen;
            for (const auto& access : accessesOf(block->getBody())) {
                if (access.write && seen.insert(access.slice.sym).second)
                    writers[access.slice.sym].push_back(block);
            }
        }
        std::vector<const ValueSymbol*> candidates;
        for (const auto& [symbol, list] : writers) {
            if (isEnumVar(*symbol) && list.size() == 1 && classify(*list.front()) == BlockKind::Clocked)
                candidates.push_back(symbol);
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](const ValueSymbol* a, const ValueSymbol* b) { return a->name < b->name; });
        for (const auto* state : candidates) {
            const auto* clocked = writers[state].front();
            gEvalScope = clocked;
            const auto& enumType = state->getType().getCanonicalType().as<EnumType>();
            std::set<uint64_t> all;
            std::map<uint64_t, std::string> names;
            bool valid = true;
            for (const auto& value : enumType.values()) {
                auto key = enumKey(value.getValue());
                if (!key) {
                    valid = false;
                    break;
                }
                all.insert(*key);
                names.try_emplace(*key, std::string(value.name));
            }
            if (!valid || all.size() < 2)
                continue;
            // Next-state source: `state <= next` in the clocked block.
            const ValueSymbol* next = nullptr;
            bool directCase = false;
            bool complexRhs = false;
            auto visitor = makeVisitor(
                [&](auto& self, const AssignmentExpression& assign) {
                    auto slice = resolveSlice(assign.left());
                    if (slice && slice->sym == state) {
                        const auto& rhs = stripImplicit(assign.right());
                        if (rhs.kind == EK::NamedValue && isEnumVar(rhs.as<NamedValueExpression>().symbol) &&
                            &rhs.as<NamedValueExpression>().symbol != state) {
                            const auto* candidate = &rhs.as<NamedValueExpression>().symbol;
                            if (next && next != candidate)
                                complexRhs = true;
                            next = candidate;
                        } else if (!constantOf(rhs) &&
                                   !(rhs.kind == EK::NamedValue && &rhs.as<NamedValueExpression>().symbol == state)) {
                            if (rhs.kind != EK::ConditionalOp)
                                complexRhs = true;
                        }
                    }
                    self.visitDefault(assign);
                },
                [&](auto& self, const CaseStatement& caseStmt) {
                    const auto& selector = stripImplicit(caseStmt.expr);
                    if (selector.kind == EK::NamedValue && &selector.as<NamedValueExpression>().symbol == state)
                        directCase = true;
                    self.visitDefault(caseStmt);
                });
            clocked->getBody().visit(visitor);
            if (complexRhs)
                continue;
            FsmGraph graph;
            std::set<uint64_t> resets;
            if (next && !directCase) {
                const auto it = writers.find(next);
                if (it == writers.end() || it->second.size() != 1 ||
                    classify(*it->second.front()) != BlockKind::Combinational)
                    continue;
                collectTransitions(it->second.front()->getBody(), *state, *next, std::nullopt, all, graph);
                collectResets(clocked->getBody(), *state, resets);
            } else if (!next && directCase) {
                // Single-block FSM: `if (rst) st <= S0; else case (st) ...`. The
                // leading branch holds the reset values; the rest is the graph.
                if (const auto* conditional = resetSplit(clocked->getBody(), *state)) {
                    collectResets(conditional->ifTrue, *state, resets);
                    collectTransitions(*conditional->ifFalse, *state, *state, std::nullopt, all, graph);
                } else {
                    collectTransitions(clocked->getBody(), *state, *state, std::nullopt, all, graph);
                    // Constant writes outside the state case cannot be told apart
                    // from reset values here: give up rather than guess.
                    if (!graph.fromAll.empty())
                        continue;
                }
            } else {
                continue;
            }
            if (graph.unknown || graph.items.size() < 2)
                continue;
            const auto list = eventListOf(*clocked);
            const bool singleEdge = list && !list->complex && !list->implicit && list->events.size() == 1;
            if (resets.empty()) {
                if (singleEdge && !state->getInitializer())
                    report("fsm-no-reset", path, std::string(state->name), state->location,
                           fmt::format("FSM state register '{}' has no reset, so the machine powers up in an "
                                       "arbitrary state",
                                       state->name));
                continue;
            }
            // Reachability from the reset states.
            std::set<uint64_t> seen(resets.begin(), resets.end());
            std::vector<uint64_t> work(resets.begin(), resets.end());
            for (const auto* seeds : {&graph.fromAll, &graph.recovery}) {
                for (auto to : *seeds) {
                    if (seen.insert(to).second)
                        work.push_back(to);
                }
            }
            while (!work.empty()) {
                const auto from = work.back();
                work.pop_back();
                if (auto it = graph.edges.find(from); it != graph.edges.end()) {
                    for (auto to : it->second) {
                        if (seen.insert(to).second)
                            work.push_back(to);
                    }
                }
            }
            for (const auto& [value, location] : graph.items) {
                const auto& name = names.count(value) ? names[value] : std::to_string(value);
                if (!seen.contains(value)) {
                    report("fsm-unreachable-state", path, std::string(state->name) + "." + name, location,
                           fmt::format("FSM '{}' state {} has no transition path from the reset state", state->name,
                                       name));
                    continue;
                }
                const auto it = graph.edges.find(value);
                const bool leaves =
                    (it != graph.edges.end() && !it->second.empty()) ||
                    std::any_of(graph.fromAll.begin(), graph.fromAll.end(), [&](uint64_t to) { return to != value; });
                if (!leaves)
                    report("fsm-dead-state", path, std::string(state->name) + "." + name, location,
                           fmt::format("FSM '{}' state {} has no transition to another state; once entered, "
                                       "only reset leaves it",
                                       state->name, name));
            }
        }
    }
};

} // namespace

std::vector<Issue> collectProceduralLintIssues(slang::ast::Compilation& compilation, const std::string& top) {
    SummaryScope summaries;
    ProceduralLinter linter;
    for (const auto* instance : compilation.getRoot().topInstances) {
        if (instance && (top.empty() || instance->name == top))
            linter.visitInstance(*instance, std::string(instance->name));
    }
    gEvalScope = nullptr;
    return linter.finish();
}

} // namespace connect
