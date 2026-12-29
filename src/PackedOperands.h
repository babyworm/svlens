#pragma once

#include <slang/ast/Expression.h>
#include <slang/ast/expressions/ConversionExpression.h>
#include <slang/ast/expressions/LiteralExpressions.h>
#include <slang/ast/expressions/OperatorExpressions.h>
#include <slang/ast/types/Type.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <ranges>
#include <span>

namespace svlens {

// A narrower unsigned index can exclude high elements. Literal bits in
// a concatenation may also exclude interleaved elements, e.g. {row,1'b0}.
struct IndexMask {
    uint64_t fixed = 0;
    uint64_t value = 0;
    bool allows(int64_t i) const { return (uint64_t(i) & fixed) == value; }
};

inline IndexMask indexMask(const slang::ast::Expression& index, slang::ConstantRange declared) {
    using namespace slang::ast;
    if (!index.type->isIntegral() || index.type->isSigned() || index.getConstant())
        return {};
    const auto width = index.type->getBitWidth();
    if (!width || width > 32)
        return {};
    IndexMask mask{~uint64_t{0} << width};
    if (const auto* concat = index.as_if<ConcatenationExpression>()) {
        auto shift = width;
        for (const auto* part : concat->operands()) {
            if (!part || !part->type->isIntegral() || part->type->getBitWidth() > shift)
                return {};
            const auto bits = part->type->getBitWidth();
            shift -= bits;
            // Constant folding can stop at the first variable, leaving
            // later literals without a cached value.
            const auto* literal = part->as_if<IntegerLiteral>();
            const auto* c = part->getConstant();
            if (!literal && (!c || !c->isInteger()))
                continue;
            auto number = literal ? literal->getValue() : c->integer();
            if (number.hasUnknown() || number.getBitWidth() != bits)
                return {};
            number.setSigned(false);
            const auto value = number.as<uint64_t>();
            if (!value)
                return {};
            const auto field = (uint64_t{1} << bits) - 1;
            mask.fixed |= field << shift;
            mask.value |= (*value & field) << shift;
        }
        if (shift)
            return {};
    }
    // Leave unknown, out-of-bounds and unrestricted selections alone.
    if (int64_t(mask.value) < declared.lower() || int64_t(mask.value | ~mask.fixed) > declared.upper() ||
        (uint64_t{1} << std::popcount(~mask.fixed)) == declared.fullWidth())
        return {};
    return mask;
}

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
