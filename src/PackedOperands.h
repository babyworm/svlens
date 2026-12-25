#pragma once

#include <slang/ast/Expression.h>
#include <slang/ast/expressions/ConversionExpression.h>
#include <slang/ast/expressions/OperatorExpressions.h>
#include <slang/ast/types/Type.h>

#include <algorithm>
#include <ranges>
#include <span>

namespace svlens {

// In a sized integer sum or difference, output j can read bits 0..j
// of either elaborated operand. Extension is handled at each operand.
inline bool hasCarryPrefix(const slang::ast::BinaryExpression& op) {
    using slang::ast::BinaryOperator;
    if ((op.op != BinaryOperator::Add && op.op != BinaryOperator::Subtract) || !op.type->isIntegral())
        return false;
    const auto width = op.type->getBitWidth();
    return width && op.left().type->isIntegral() && op.right().type->isIntegral() &&
           op.left().type->getBitWidth() == width && op.right().type->getBitWidth() == width;
}

// Two zero-extended addends can carry at most one bit past the wider
// operand. A negative result (including a borrow) can fill the entire word.
inline auto liveSumWidth(const slang::ast::BinaryExpression& op) {
    using namespace slang::ast;
    const auto width = op.type->getBitWidth();
    if (op.op != BinaryOperator::Add || op.type->isSigned())
        return width;
    auto live = [width](const Expression& expr) {
        const auto* cast = expr.as_if<ConversionExpression>();
        if (!cast || !cast->isImplicit() || expr.type->isSigned() || !cast->operand().type->isIntegral())
            return width;
        // Propagated conversions extend according to the operation's sign.
        // Ordinary conversions extend according to the input's sign.
        const auto& source = *cast->operand().type;
        if (cast->conversionKind != ConversionKind::Propagated && source.isSigned())
            return width;
        return source.getBitWidth();
    };
    const auto bits = std::max(live(op.left()), live(op.right()));
    return bits < width ? bits + 1 : width;
}

// Slang expands indexed patterns in increasing index order, and evaluates
// constants that way. A descending dimension, packed or not, needs reversing.
// Named fields and simple positional patterns already start at the most
// significant operand.
inline auto inDeclarationOrder(const slang::ast::Expression& expr,
                               std::span<const slang::ast::Expression* const> parts) {
    const bool reverse = expr.kind == slang::ast::ExpressionKind::StructuredAssignmentPattern &&
                         !expr.type->isStruct() && expr.type->hasFixedRange() &&
                         expr.type->getFixedRange().isLittleEndian();
    return std::views::iota(size_t{0}, parts.size()) |
           std::views::transform([parts, reverse](size_t i) { return parts[reverse ? parts.size() - 1 - i : i]; });
}

} // namespace svlens
