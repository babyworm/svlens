#pragma once

#include "slang/ast/ASTVisitor.h"
#include "slang/ast/EvalContext.h"

#include <optional>

namespace sv_cdccheck {

// A procedural if treats X as false, whereas a mux can merge both arms.
// Neither is sufficient evidence for an unconditional synchronizer copy.
inline std::optional<bool> constantBranch(const auto& branch) {
    if (branch.conditions.size() != 1 || branch.conditions.front().pattern)
        return std::nullopt;
    const auto* value = branch.conditions.front().expr->getConstant();
    if (!value || !value->isInteger() || value->integer().hasUnknown())
        return std::nullopt;
    return value->isTrue();
}

// The arm that a case statement always runs, null if it runs none. No answer if slang cannot tell, or if the selector
// has an X.
inline std::optional<const slang::ast::Statement*> constantArm(const slang::ast::CaseStatement& stmt) {
    using namespace slang::ast;
    const Symbol* named = nullptr; // a typed parameter has a value only in a context
    auto find = makeVisitor([&](auto&, const ValueExpressionBase& value) { named = &value.symbol; });
    stmt.expr.visit(find);
    for (const auto& item : stmt.items)
        for (const auto* label : item.expressions)
            if (!named)
                label->visit(find);
    if (!named) // only literals
        stmt.visit(find);
    if (!named || !named->getParentScope())
        return std::nullopt;
    EvalContext context(*named);
    const auto selector = stmt.expr.eval(context);
    if (!selector || selector.hasUnknown())
        return std::nullopt;
    const auto [taken, known] = stmt.getKnownBranch(context);
    return known ? std::optional(taken) : std::nullopt;
}

} // namespace sv_cdccheck
