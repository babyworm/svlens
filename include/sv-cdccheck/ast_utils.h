#pragma once

#include "slang/ast/Expression.h"
#include "slang/ast/Statement.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "sv-cdccheck/types.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace slang::ast {
class CaseStatement;
}

namespace sv_cdccheck {

/// Extract signal name from a NamedValueExpression
std::string extractSignalName(const slang::ast::Expression& expr);

/// Collect all referenced signal names from an expression (RHS of assignment).
/// Handles NamedValue, HierarchicalValue, UnaryOp, BinaryOp, ConditionalOp,
/// Concatenation, ElementSelect, RangeSelect, and Conversion expressions.
void collectReferencedSignals(const slang::ast::Expression& expr,
                              std::vector<std::string>& signals);

/// Visit resolved data reads for Setup_port01, including enclosing-scope
/// reads in called functions and the connected members of interface modports.
void visitSetupReads(const slang::ast::Expression& expr, const std::function<void(const slang::ast::Symbol&)>& emit);

/// Boolean structure of an expression used as a condition or a condition
/// net's driver. Signal leaves are named as collectReferencedSignals names
/// them; parameters, enum values and literals become Zero / One.
GuardExpr buildGuardExpr(const slang::ast::Expression& expr);

/// True when an expression only routes bits: names, member accesses,
/// constant-index selects, concatenations, replications, conversions, and
/// constants. Such an expression adds no logic in front of a synchronizer.
bool isPureWiring(const slang::ast::Expression& expr);

/// Dotted reference name for a NamedValue / MemberAccess chain
/// (`cfg_i.en`); empty for any other expression.
std::string memberReferenceName(const slang::ast::Expression& expr);

/// Per-variable assignment info: LHS variable name + all RHS signal names
struct AssignInfo {
    std::string lhs_name;
    std::vector<std::string> rhs_signals;
    // The RHS only routes bits (see isPureWiring).
    bool rhs_pure = false;
};

/// Collect assignments from a statement tree. For each assignment LHS = RHS,
/// records which signals the RHS references.
void collectAssignments(const slang::ast::Statement& stmt, std::vector<AssignInfo>& assignments,
                        const slang::ast::Symbol* owner = nullptr);

/// A known case choice, including a known choice of no branch. Runtime
/// selectors return nullopt; both FF and edge collection use the same result.
std::optional<const slang::ast::Statement*> knownCaseBranch(const slang::ast::CaseStatement& statement,
                                                            const slang::ast::Symbol& owner);

/// Split an Assignment expression into one (lhs_name, rhs_signals) pair per
/// LHS sub-target and invoke `emit` for each. Handles three LHS kinds:
///   - NamedValue: emits one pair with the full RHS fanin.
///   - Concatenation paired with a same-arity / width-matching RHS
///     concatenation: emits per-position pairs (each LHS slice gets only
///     its matching RHS slice's fanin -- avoids the false direct edge
///     that a full-fanin broadcast would introduce in the ZipCPU
///     `{wq2,wq1} <= {wq1,rgray}` 2-FF idiom).
///   - Concatenation in any other shape (RHS not a concat, or arity /
///     widths mismatch): broadcasts the full RHS fanin to each LHS
///     operand.
/// Other LHS kinds (ElementSelect, RangeSelect, ...) are silently skipped.
void splitAssignmentByLHS(
    const slang::ast::AssignmentExpression& assign,
    const std::function<void(std::string, std::vector<std::string>)>& emit);

/// The expression-preserving form of splitAssignmentByLHS for symbol-based consumers.
void forEachAssignmentRHS(const slang::ast::AssignmentExpression& assign,
                          const std::function<void(std::string, const slang::ast::Expression&)>& emit);

} // namespace sv_cdccheck
