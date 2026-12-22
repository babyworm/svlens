#pragma once

#include <slang/ast/Expression.h>
#include <slang/ast/types/Type.h>

#include <ranges>
#include <span>

namespace svlens {

// Slang expands indexed patterns in increasing index order. Only a
// descending packed dimension needs reversing. Named fields and simple
// positional patterns already start at the most significant operand.
inline auto inDeclarationOrder(const slang::ast::Expression& expr,
                               std::span<const slang::ast::Expression* const> parts) {
    const bool reverse = expr.kind == slang::ast::ExpressionKind::StructuredAssignmentPattern &&
                         expr.type->isPackedArray() && expr.type->getFixedRange().isLittleEndian();
    return std::views::iota(size_t{0}, parts.size()) |
           std::views::transform([parts, reverse](size_t i) { return parts[reverse ? parts.size() - 1 - i : i]; });
}

} // namespace svlens
