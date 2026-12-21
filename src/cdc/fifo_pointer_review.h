#pragma once

#include <optional>

namespace slang::ast {
class AssignmentExpression;
class Statement;
class Symbol;
} // namespace slang::ast

namespace sv_cdccheck {

// Diagnostic evidence only. This does not establish Gray encoding across resets.
struct PointerUpdate {
    const slang::ast::Symbol* counter;
    int step;
    bool binary_copy;
    const slang::ast::AssignmentExpression* assignment;
};

std::optional<PointerUpdate> reviewPointerUpdate(const slang::ast::Statement& body, const slang::ast::Symbol& pointer);

} // namespace sv_cdccheck
