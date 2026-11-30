#include "sv-cdccheck/ast_utils.h"

#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/expressions/LiteralExpressions.h"
#include "slang/ast/symbols/ParameterSymbols.h"
#include "slang/ast/types/AllTypes.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/types/Type.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/ASTVisitor.h"
#include "slang/ast/SystemSubroutine.h"

#include <algorithm>

namespace sv_cdccheck {

std::string extractSignalName(const slang::ast::Expression& expr) {
    if (expr.kind == slang::ast::ExpressionKind::NamedValue) {
        auto& named = expr.as<slang::ast::NamedValueExpression>();
        return std::string(named.symbol.name);
    }
    return "";
}

// Like extractSignalName but resolves ElementSelect / RangeSelect to
// the base register name (e.g. `b[0]` and `b[3:0]` both return "b").
// Used for LHS assignment targets where a bit-select on a multi-bit
// register still drives the FF as a whole, so the connectivity
// tracker must record `b` as the FF target.
static std::string extractLHSBaseName(const slang::ast::Expression& expr) {
    switch (expr.kind) {
        case slang::ast::ExpressionKind::NamedValue:
            return std::string(expr.as<slang::ast::NamedValueExpression>().symbol.name);
        case slang::ast::ExpressionKind::MemberAccess: {
            const auto& member = expr.as<slang::ast::MemberAccessExpression>();
            auto base = extractLHSBaseName(member.value());
            return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
        }
        case slang::ast::ExpressionKind::ElementSelect:
            return extractLHSBaseName(
                expr.as<slang::ast::ElementSelectExpression>().value());
        case slang::ast::ExpressionKind::RangeSelect:
            return extractLHSBaseName(
                expr.as<slang::ast::RangeSelectExpression>().value());
        default:
            return "";
    }
}

static std::string extractMemberReferenceName(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    if (expr.kind == EK::NamedValue || expr.kind == EK::HierarchicalValue) {
        const auto& symbol = expr.as<slang::ast::ValueExpressionBase>().symbol;
        if (symbol.kind == slang::ast::SymbolKind::Parameter || symbol.kind == slang::ast::SymbolKind::TypeParameter ||
            symbol.kind == slang::ast::SymbolKind::EnumValue)
            return {};
        return expr.kind == EK::HierarchicalValue ? symbol.getHierarchicalPath() : std::string(symbol.name);
    }
    if (expr.kind == EK::MemberAccess) {
        const auto& member = expr.as<slang::ast::MemberAccessExpression>();
        auto base = extractMemberReferenceName(member.value());
        return base.empty() ? std::string{} : base + "." + std::string(member.member.name);
    }
    return {};
}

std::string memberReferenceName(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    if (expr.kind == EK::HierarchicalValue)
        return {};
    return extractMemberReferenceName(expr);
}

bool isPureWiring(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    auto constantIndex = [](const slang::ast::Expression& index) {
        std::vector<std::string> refs;
        collectReferencedSignals(index, refs);
        return refs.empty();
    };
    switch (expr.kind) {
    case EK::NamedValue:
    case EK::HierarchicalValue:
    case EK::IntegerLiteral:
    case EK::UnbasedUnsizedIntegerLiteral:
        return true;
    case EK::MemberAccess:
        return isPureWiring(expr.as<slang::ast::MemberAccessExpression>().value());
    case EK::Conversion:
        return isPureWiring(expr.as<slang::ast::ConversionExpression>().operand());
    case EK::Concatenation:
        for (const auto* op : expr.as<slang::ast::ConcatenationExpression>().operands())
            if (!op || !isPureWiring(*op))
                return false;
        return true;
    case EK::Replication:
        return isPureWiring(expr.as<slang::ast::ReplicationExpression>().concat());
    case EK::ElementSelect: {
        const auto& sel = expr.as<slang::ast::ElementSelectExpression>();
        return constantIndex(sel.selector()) && isPureWiring(sel.value());
    }
    case EK::RangeSelect: {
        const auto& sel = expr.as<slang::ast::RangeSelectExpression>();
        return constantIndex(sel.left()) && constantIndex(sel.right()) && isPureWiring(sel.value());
    }
    default:
        return false;
    }
}

void collectReferencedSignals(const slang::ast::Expression& expr,
                              std::vector<std::string>& signals) {
    switch (expr.kind) {
        case slang::ast::ExpressionKind::NamedValue:
        case slang::ast::ExpressionKind::HierarchicalValue: {
            auto& named = expr.as<slang::ast::ValueExpressionBase>();
            // Filter out compile-time constants (parameters, enum
            // values, type parameters). They are NOT runtime fanin
            // signals and counting them inflates fanin.size(), which
            // breaks the relaxed sync_verifier::findNextFF check
            // (`fanin.size() <= 1`) for any FF that resets to a
            // parameter -- the OpenTitan prim_flop pattern
            // `q_o <= ResetValue` in particular.
            switch (named.symbol.kind) {
                case slang::ast::SymbolKind::Parameter:
                case slang::ast::SymbolKind::TypeParameter:
                case slang::ast::SymbolKind::EnumValue:
                    return;
                default:
                    break;
            }
            // For hierarchical references (`u_sync.q` from parent),
            // push the FULL hierarchical path so the connectivity
            // tracker can resolve the FFNode directly via
            // output_map. The leaf name "q" alone is ambiguous when
            // multiple submodules share the same internal signal
            // name. NamedValue stays at the leaf.
            std::string name;
            if (expr.kind == slang::ast::ExpressionKind::HierarchicalValue) {
                name = named.symbol.getHierarchicalPath();
            } else {
                name = std::string(named.symbol.name);
            }
            if (std::find(signals.begin(), signals.end(), name) == signals.end())
                signals.push_back(std::move(name));
            return;
        }
        case slang::ast::ExpressionKind::UnaryOp: {
            auto& unary = expr.as<slang::ast::UnaryExpression>();
            collectReferencedSignals(unary.operand(), signals);
            return;
        }
        case slang::ast::ExpressionKind::BinaryOp: {
            auto& binary = expr.as<slang::ast::BinaryExpression>();
            collectReferencedSignals(binary.left(), signals);
            collectReferencedSignals(binary.right(), signals);
            return;
        }
        case slang::ast::ExpressionKind::ConditionalOp: {
            auto& cond = expr.as<slang::ast::ConditionalExpression>();
            for (auto& condition : cond.conditions)
                collectReferencedSignals(*condition.expr, signals);
            collectReferencedSignals(cond.left(), signals);
            collectReferencedSignals(cond.right(), signals);
            return;
        }
        case slang::ast::ExpressionKind::Concatenation: {
            auto& concat = expr.as<slang::ast::ConcatenationExpression>();
            for (auto* op : concat.operands())
                collectReferencedSignals(*op, signals);
            return;
        }
        case slang::ast::ExpressionKind::Replication: {
            // `{N{expr}}` -- the count is a constant in synthesizable
            // RTL, so the only signals come from the replicated body.
            auto& rep = expr.as<slang::ast::ReplicationExpression>();
            collectReferencedSignals(rep.concat(), signals);
            return;
        }
        case slang::ast::ExpressionKind::ElementSelect: {
            auto& sel = expr.as<slang::ast::ElementSelectExpression>();
            collectReferencedSignals(sel.value(), signals);
            return;
        }
        case slang::ast::ExpressionKind::RangeSelect: {
            auto& sel = expr.as<slang::ast::RangeSelectExpression>();
            collectReferencedSignals(sel.value(), signals);
            return;
        }
        case slang::ast::ExpressionKind::MemberAccess: {
            auto name = extractMemberReferenceName(expr);
            if (!name.empty() && std::find(signals.begin(), signals.end(), name) == signals.end())
                signals.push_back(std::move(name));
            return;
        }
        case slang::ast::ExpressionKind::Conversion: {
            auto& conv = expr.as<slang::ast::ConversionExpression>();
            collectReferencedSignals(conv.operand(), signals);
            return;
        }
        default:
            return;
    }
}

void visitSetupReads(const slang::ast::Expression& expr, const std::function<void(const slang::ast::Symbol&)>& emit) {
    using namespace slang::ast;
    std::unordered_set<const SubroutineSymbol*> visited;
    auto reads = makeVisitor(
        [&](auto& visitor, const ValueExpressionBase& value) {
            if (value.symbol.kind == SymbolKind::ModportPort) {
                if (const auto* connection = value.symbol.as<ModportPortSymbol>().getConnectionExpr())
                    connection->visit(visitor);
            } else {
                emit(value.symbol);
            }
        },
        [&](auto& visitor, const CallExpression& call) {
            if (const auto* sys = std::get_if<CallExpression::SystemCallInfo>(&call.subroutine)) {
                call.visitExprsNoArgs(visitor);
                const auto args = call.arguments();
                for (size_t i = 0; i < args.size(); ++i) {
                    if (!sys->subroutine->isArgUnevaluated(i))
                        args[i]->visit(visitor);
                }
                return;
            }
            visitor.visitDefault(call); // actual arguments at this call site
            const auto* sub = std::get<const SubroutineSymbol*>(call.subroutine);
            if (visited.insert(sub).second)
                sub->getBody().visit(visitor);
        },
        [](auto& visitor, const AssignmentExpression& assign) {
            // A write in a called function does not read its target.
            if (assign.isCompound())
                assign.left().visit(visitor);
            assign.right().visit(visitor);
        },
        [](auto& visitor, const VariableDeclStatement& decl) {
            if (const auto* init = decl.symbol.getInitializer())
                init->visit(visitor);
        });
    expr.visit(reads);
}

namespace {
GuardExpr guardOf(GuardExpr::Op op, std::vector<GuardExpr> args = {}) {
    GuardExpr g;
    g.op = op;
    g.args = std::move(args);
    return g;
}

GuardExpr guardConstant(const slang::ConstantValue& value) {
    if (!value.isInteger())
        return guardOf(GuardExpr::Op::Opaque);
    return guardOf(value.isTrue() ? GuardExpr::Op::One : GuardExpr::Op::Zero);
}

// Only a top-level input or its constant bit select is an external mask.
// A child input can be driven by a first synchronizer stage in its parent.
bool isPrimaryInputMask(const slang::ast::Expression& expr) {
    using namespace slang::ast;
    const Expression* base = &expr;
    if (expr.kind == ExpressionKind::ElementSelect) {
        const auto& select = expr.as<ElementSelectExpression>();
        const auto* index = select.selector().getConstant();
        if (!index || !index->isInteger() || index->integer().hasUnknown())
            return false;
        base = &select.value();
    }
    if (base->kind != ExpressionKind::NamedValue)
        return false;
    const auto& symbol = base->as<NamedValueExpression>().symbol;
    const auto* port = symbol.getFirstPortBackref();
    if (!port || port->getNextBackreference() || port->port->internalSymbol != &symbol ||
        port->port->direction != ArgumentDirection::In)
        return false;
    const auto* body = symbol.getParentScope()->getContainingInstance();
    return body && body->parentInstance && body->parentInstance->isTopLevel();
}

} // namespace

GuardExpr buildGuardExpr(const slang::ast::Expression& expr) {
    using EK = slang::ast::ExpressionKind;
    using Op = GuardExpr::Op;
    switch (expr.kind) {
    case EK::IntegerLiteral:
        return guardOf(expr.as<slang::ast::IntegerLiteral>().getValue() == 0 ? Op::Zero : Op::One);
    case EK::UnbasedUnsizedIntegerLiteral: {
        const auto bit = expr.as<slang::ast::UnbasedUnsizedIntegerLiteral>().getLiteralValue();
        if (bit.isUnknown())
            return guardOf(Op::Opaque);
        return guardOf(bit.value ? Op::One : Op::Zero);
    }
    case EK::NamedValue:
    case EK::HierarchicalValue: {
        const auto& symbol = expr.as<slang::ast::ValueExpressionBase>().symbol;
        if (symbol.kind == slang::ast::SymbolKind::Parameter)
            return guardConstant(symbol.as<slang::ast::ParameterSymbol>().getValue());
        if (symbol.kind == slang::ast::SymbolKind::EnumValue)
            return guardConstant(symbol.as<slang::ast::EnumValueSymbol>().getValue());
        std::vector<std::string> names;
        collectReferencedSignals(expr, names);
        if (names.size() != 1)
            return guardOf(Op::Opaque);
        GuardExpr leaf = guardOf(Op::Signal);
        leaf.name = names.front();
        leaf.hierarchical = expr.kind == EK::HierarchicalValue;
        return leaf;
    }
    case EK::MemberAccess: {
        auto name = extractMemberReferenceName(expr);
        if (name.empty())
            return guardOf(Op::Opaque);
        GuardExpr leaf = guardOf(Op::Signal);
        leaf.name = std::move(name);
        return leaf;
    }
    case EK::Conversion:
        return buildGuardExpr(expr.as<slang::ast::ConversionExpression>().operand());
    case EK::UnaryOp: {
        const auto& unary = expr.as<slang::ast::UnaryExpression>();
        auto operand = buildGuardExpr(unary.operand());
        using UO = slang::ast::UnaryOperator;
        if (unary.op == UO::LogicalNot ||
            (unary.op == UO::BitwiseNot && unary.operand().type && unary.operand().type->getBitWidth() == 1))
            return guardOf(Op::Not, {std::move(operand)});
        return guardOf(Op::Mix, {std::move(operand)});
    }
    case EK::BinaryOp: {
        const auto& binary = expr.as<slang::ast::BinaryExpression>();
        using BO = slang::ast::BinaryOperator;
        std::vector<GuardExpr> args{buildGuardExpr(binary.left()), buildGuardExpr(binary.right())};
        switch (binary.op) {
        case BO::LogicalAnd:
        case BO::BinaryAnd:
            if (isPrimaryInputMask(binary.left()))
                return guardOf(Op::InputMask, {std::move(args[1])});
            if (isPrimaryInputMask(binary.right()))
                return guardOf(Op::InputMask, {std::move(args[0])});
            return guardOf(Op::And, std::move(args));
        case BO::LogicalOr:
        case BO::BinaryOr:
            return guardOf(Op::Or, std::move(args));
        default:
            return guardOf(Op::Mix, std::move(args));
        }
    }
    case EK::ConditionalOp: {
        const auto& cond = expr.as<slang::ast::ConditionalExpression>();
        GuardExpr select = guardOf(Op::Select, {buildGuardExpr(cond.left()), buildGuardExpr(cond.right())});
        for (const auto& condition : cond.conditions)
            select.controls.push_back(buildGuardExpr(*condition.expr));
        return select;
    }
    case EK::ElementSelect: {
        const auto& sel = expr.as<slang::ast::ElementSelectExpression>();
        GuardExpr select = guardOf(Op::Select, {buildGuardExpr(sel.value())});
        select.controls.push_back(buildGuardExpr(sel.selector()));
        return select;
    }
    case EK::RangeSelect: {
        const auto& sel = expr.as<slang::ast::RangeSelectExpression>();
        GuardExpr select = guardOf(Op::Select, {buildGuardExpr(sel.value())});
        select.controls.push_back(buildGuardExpr(sel.left()));
        select.controls.push_back(buildGuardExpr(sel.right()));
        return select;
    }
    case EK::Concatenation: {
        // Nonzero when any operand is.
        std::vector<GuardExpr> args;
        for (const auto* op : expr.as<slang::ast::ConcatenationExpression>().operands())
            args.push_back(op ? buildGuardExpr(*op) : guardOf(Op::Opaque));
        return guardOf(Op::Or, std::move(args));
    }
    case EK::Replication:
        return buildGuardExpr(expr.as<slang::ast::ReplicationExpression>().concat());
    default:
        return guardOf(Op::Opaque);
    }
}

// Recursive helper: paired LHS/RHS expressions are split positional
// when both are same-arity, width-matching concatenations; otherwise
// the RHS is broadcast to every leaf in the LHS subtree. Recursion
// handles arbitrary nesting depth (`{{{a,b},{c,d}},{e,f}}`).
// Round 13: replaces the previous 2-level hand-inlined version that
// would silently fall through to broadcast on 3+ levels.
//
// Depth guard: synthesizable RTL never nests concats more than a
// handful of levels (3-4 in the wildest cases). At MAX_DEPTH the
// helper falls through to broadcast rather than recursing further,
// preventing stack exhaustion on adversarial input.
static constexpr int kMaxConcatDepth = 64;

static void splitConcatPair(const slang::ast::Expression& lhs, const slang::ast::Expression& rhs,
                            const std::function<void(std::string, const slang::ast::Expression&)>& emit,
                            int depth = 0) {
    if (depth >= kMaxConcatDepth) {
        // Adversarial input: stop recursing. Broadcast the full RHS
        // fanin to every leaf reachable in the LHS via the same
        // local broadcast lambda used by the normal fallback.
        std::function<void(const slang::ast::Expression&)> broadcast =
            [&](const slang::ast::Expression& sub) {
                if (std::string base = extractLHSBaseName(sub); !base.empty()) {
                    emit(std::move(base), rhs);
                    return;
                }
                if (sub.kind == slang::ast::ExpressionKind::Concatenation) {
                    auto& inner = sub.as<slang::ast::ConcatenationExpression>();
                    for (auto* op : inner.operands())
                        if (op) broadcast(*op);
                }
            };
        broadcast(lhs);
        return;
    }
    // Single-target LHS path: NamedValue / ElementSelect /
    // RangeSelect drilled to its base register name.
    if (std::string base = extractLHSBaseName(lhs); !base.empty()) {
        emit(std::move(base), rhs);
        return;
    }

    if (lhs.kind != slang::ast::ExpressionKind::Concatenation) return;
    auto& lhs_cat = lhs.as<slang::ast::ConcatenationExpression>();
    auto lhs_ops = lhs_cat.operands();

    // Positional matching only when RHS is also a same-arity,
    // width-matching concatenation. Defensive null guard on the
    // type pointers covers slang error-recovery cases.
    bool positional = false;
    const slang::ast::ConcatenationExpression* rhs_cat = nullptr;
    if (rhs.kind == slang::ast::ExpressionKind::Concatenation) {
        rhs_cat = &rhs.as<slang::ast::ConcatenationExpression>();
        if (rhs_cat->operands().size() == lhs_ops.size()) {
            positional = true;
            auto rhs_ops = rhs_cat->operands();
            for (size_t i = 0; i < lhs_ops.size(); ++i) {
                if (!lhs_ops[i] || !rhs_ops[i] ||
                    !lhs_ops[i]->type || !rhs_ops[i]->type ||
                    lhs_ops[i]->type->getBitWidth() !=
                    rhs_ops[i]->type->getBitWidth()) {
                    positional = false;
                    break;
                }
            }
        }
    }

    if (positional) {
        auto rhs_ops = rhs_cat->operands();
        for (size_t i = 0; i < lhs_ops.size(); ++i)
            splitConcatPair(*lhs_ops[i], *rhs_ops[i], emit, depth + 1);
        return;
    }

    // Fallback: broadcast the full RHS fanin to every leaf name in
    // the LHS subtree (recursing into nested concats so a 3-level
    // LHS still sees all its leaves named).
    std::function<void(const slang::ast::Expression&)> broadcast_lhs =
        [&](const slang::ast::Expression& sub) {
            if (std::string base = extractLHSBaseName(sub); !base.empty()) {
                emit(std::move(base), rhs);
                return;
            }
            if (sub.kind == slang::ast::ExpressionKind::Concatenation) {
                auto& inner = sub.as<slang::ast::ConcatenationExpression>();
                for (auto* op : inner.operands()) {
                    if (op) broadcast_lhs(*op);
                }
            }
        };
    for (auto* op : lhs_ops) {
        if (op) broadcast_lhs(*op);
    }
}

void forEachAssignmentRHS(const slang::ast::AssignmentExpression& assign,
                          const std::function<void(std::string, const slang::ast::Expression&)>& emit) {
    splitConcatPair(assign.left(), assign.right(), emit);
}

void splitAssignmentByLHS(const slang::ast::AssignmentExpression& assign,
                          const std::function<void(std::string, std::vector<std::string>)>& emit) {
    forEachAssignmentRHS(assign, [&](std::string target, const slang::ast::Expression& rhs) {
        std::vector<std::string> signals;
        collectReferencedSignals(rhs, signals);
        emit(std::move(target), std::move(signals));
    });
}

std::optional<const slang::ast::Statement*> knownCaseBranch(const slang::ast::CaseStatement& statement,
                                                            const slang::ast::Symbol& owner) {
    const auto* selector = statement.expr.getConstant();
    if (!selector || !*selector || statement.condition == slang::ast::CaseStatementCondition::Inside)
        return std::nullopt;
    slang::ast::EvalContext context(owner);
    const auto [branch, known] = statement.getKnownBranch(context);
    return known ? std::optional<const slang::ast::Statement*>{branch} : std::nullopt;
}

void collectAssignments(const slang::ast::Statement& stmt, std::vector<AssignInfo>& assignments,
                        const slang::ast::Symbol* owner) {
    switch (stmt.kind) {
        case slang::ast::StatementKind::ExpressionStatement: {
            auto& exprStmt = stmt.as<slang::ast::ExpressionStatement>();
            auto& expr = exprStmt.expr;
            if (expr.kind == slang::ast::ExpressionKind::Assignment) {
                const auto& assign = expr.as<slang::ast::AssignmentExpression>();
                const bool rhs_pure = isPureWiring(assign.right());
                splitAssignmentByLHS(
                    assign, [&assignments, rhs_pure](std::string lhs_name, std::vector<std::string> rhs_signals) {
                        AssignInfo info;
                        info.lhs_name = std::move(lhs_name);
                        info.rhs_signals = std::move(rhs_signals);
                        info.rhs_pure = rhs_pure;
                        assignments.push_back(std::move(info));
                    });
            }
            break;
        }
        case slang::ast::StatementKind::Timed: {
            auto& timed = stmt.as<slang::ast::TimedStatement>();
            collectAssignments(timed.stmt, assignments, owner);
            break;
        }
        case slang::ast::StatementKind::Block: {
            auto& block = stmt.as<slang::ast::BlockStatement>();
            collectAssignments(block.body, assignments, owner);
            break;
        }
        case slang::ast::StatementKind::List: {
            auto& list = stmt.as<slang::ast::StatementList>();
            for (auto* child : list.list)
                if (child)
                    collectAssignments(*child, assignments, owner);
            break;
        }
        case slang::ast::StatementKind::Conditional: {
            auto& cond = stmt.as<slang::ast::ConditionalStatement>();
            collectAssignments(cond.ifTrue, assignments, owner);
            if (cond.ifFalse)
                collectAssignments(*cond.ifFalse, assignments, owner);
            break;
        }
        case slang::ast::StatementKind::Case: {
            const auto& cs = stmt.as<slang::ast::CaseStatement>();
            if (owner) {
                if (const auto selected = knownCaseBranch(cs, *owner)) {
                    if (*selected)
                        collectAssignments(**selected, assignments, owner);
                    break;
                }
            }
            for (const auto& item : cs.items)
                collectAssignments(*item.stmt, assignments, owner);
            if (cs.defaultCase)
                collectAssignments(*cs.defaultCase, assignments, owner);
            break;
        }
        case slang::ast::StatementKind::PatternCase: {
            const auto& cs = stmt.as<slang::ast::PatternCaseStatement>();
            for (const auto& item : cs.items)
                collectAssignments(*item.stmt, assignments, owner);
            if (cs.defaultCase)
                collectAssignments(*cs.defaultCase, assignments, owner);
            break;
        }
        default: break;
    }
}

} // namespace sv_cdccheck
