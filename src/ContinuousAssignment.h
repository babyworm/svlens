#pragma once

#include <unordered_map>

namespace slang::ast {
class AssignmentExpression;
class Symbol;
} // namespace slang::ast

namespace svlens {

// Returns the assignment a scope member uses to drive a net continuously:
// an `assign` item, or a net declaration assignment such as `wire w = expr;`.
// slang keeps the latter only as the net's initializer, so each call builds
// an equivalent assignment in the owning compilation's arena: the result is
// not pointer-stable, lives as long as that compilation, and the call is not
// thread-safe. Use ContinuousAssignmentCache wherever a scope can be scanned
// more than once. Variable initializers run once and are not continuous
// drivers. Returns nullptr for any other member, including an invalid
// assignment.
const slang::ast::AssignmentExpression* continuousAssignment(const slang::ast::Symbol& member);

// Memoizes continuousAssignment() so each net declaration assignment is built
// once per cache. A cache must not outlive the compilation that owns the
// symbols it has seen.
class ContinuousAssignmentCache {
public:
    const slang::ast::AssignmentExpression* operator()(const slang::ast::Symbol& member);

private:
    std::unordered_map<const slang::ast::Symbol*, const slang::ast::AssignmentExpression*> nets_;
};

} // namespace svlens
