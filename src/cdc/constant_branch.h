#pragma once

#include "slang/ast/Expression.h"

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

} // namespace sv_cdccheck
