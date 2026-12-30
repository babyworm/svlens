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

// Only fixed bits can exclude a mux input. Two uses of the same address
// bit can select different branches of the synthesized mux tree.
struct IndexMask {
    uint64_t fixed = 0;
    uint64_t value = 0;
    bool allows(int64_t i) const { return (uint64_t(i) & fixed) == value; }
};

// A caller may supply proven wire and packed-field aliases. Bound the
// total lookups too, since several operands can share a driver.
struct IndexSources {
    const slang::ast::Expression* (*lookup)(const slang::ast::Expression&, unsigned& offset);
    unsigned remaining = 128;
};

inline IndexMask fixedIndexBits(const slang::ast::Expression& expr, unsigned depth = 0,
                                IndexSources* sources = nullptr) {
    using namespace slang::ast;
    using BO = BinaryOperator;
    if (depth > 16 || !expr.type->isIntegral())
        return {};
    const auto width = expr.type->getBitWidth();
    if (!width || width > 32)
        return {};
    const auto all = (uint64_t{1} << width) - 1;
    // Constant folding may stop at the first variable in a concatenation.
    const auto* literal = expr.as_if<IntegerLiteral>();
    const auto* c = expr.getConstant();
    if (literal || (c && c->isInteger())) {
        auto number = literal ? literal->getValue() : c->integer();
        if (number.hasUnknown() || number.getBitWidth() != width)
            return {};
        number.setSigned(false);
        if (const auto value = number.as<uint64_t>())
            return {all, *value & all};
        return {};
    }
    auto child = [depth, sources](const Expression& part) { return fixedIndexBits(part, depth + 1, sources); };
    if (const auto* concat = expr.as_if<ConcatenationExpression>()) {
        IndexMask mask;
        auto shift = width;
        for (const auto* part : concat->operands()) {
            if (!part || !part->type->isIntegral() || part->type->getBitWidth() > shift)
                return {};
            shift -= part->type->getBitWidth();
            const auto field = child(*part);
            mask.fixed |= field.fixed << shift;
            mask.value |= field.value << shift;
        }
        return shift ? IndexMask{} : mask;
    }
    if (const auto* cast = expr.as_if<ConversionExpression>()) {
        const auto& source = *cast->operand().type;
        if (!source.isIntegral())
            return {};
        auto input = child(cast->operand());
        const bool sign =
            cast->conversionKind == ConversionKind::Propagated ? expr.type->isSigned() : source.isSigned();
        if (!sign && source.getBitWidth() < width)
            input.fixed |= all << source.getBitWidth();
        return {input.fixed & all, input.value & all};
    }
    if (const auto* unary = expr.as_if<UnaryExpression>();
        unary && unary->op == UnaryOperator::BitwiseNot && unary->operand().type->getBitWidth() == width) {
        const auto a = child(unary->operand());
        return {a.fixed, a.fixed ^ a.value};
    }
    const auto* op = expr.as_if<BinaryExpression>();
    if (!op && sources && sources->remaining) {
        unsigned offset = 0;
        if (const auto* base = sources->lookup(expr, offset); base && offset < 32) {
            --sources->remaining;
            const auto bits = child(*base);
            return {(bits.fixed >> offset) & all, (bits.value >> offset) & all};
        }
    }
    if (!op || op->left().type->getBitWidth() != width)
        return {};
    if ((op->op == BO::BinaryAnd || op->op == BO::BinaryOr) && op->right().type->getBitWidth() == width) {
        const auto a = child(op->left()), b = child(op->right());
        const auto both = a.fixed & b.fixed;
        if (op->op == BO::BinaryOr)
            return {both | a.value | b.value, a.value | b.value};
        return {both | (a.fixed ^ a.value) | (b.fixed ^ b.value), a.value & b.value};
    }
    const bool left = op->op == BO::LogicalShiftLeft || op->op == BO::ArithmeticShiftLeft;
    if (!left && op->op != BO::LogicalShiftRight && op->op != BO::ArithmeticShiftRight)
        return {};
    const auto count = child(op->right());
    const auto bits = op->right().type->getBitWidth();
    if (!bits || bits > 32 || count.fixed != (uint64_t{1} << bits) - 1)
        return {};
    const auto n = std::min<uint64_t>(count.value, width);
    const auto a = child(op->left());
    if (left)
        return {((a.fixed << n) | ((uint64_t{1} << n) - 1)) & all, (a.value << n) & all};
    const bool sign = op->op == BO::ArithmeticShiftRight && op->left().type->isSigned();
    return {(a.fixed >> n) | (sign ? 0 : all ^ (all >> n)), a.value >> n};
}

inline IndexMask indexMask(const slang::ast::Expression& index, slang::ConstantRange declared, IndexMask mask) {
    if (!index.type->isIntegral() || index.type->isSigned() || index.getConstant())
        return {};
    const auto width = index.type->getBitWidth();
    if (!width || width > 32)
        return {};
    mask.fixed |= ~uint64_t{0} << width;
    // Leave unknown, out-of-bounds and unrestricted selections alone.
    if (int64_t(mask.value) < declared.lower() || int64_t(mask.value | ~mask.fixed) > declared.upper() ||
        (uint64_t{1} << std::popcount(~mask.fixed)) == declared.fullWidth())
        return {};
    return mask;
}

inline IndexMask indexMask(const slang::ast::Expression& index, slang::ConstantRange declared) {
    return indexMask(index, declared, fixedIndexBits(index));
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
