#pragma once

#include <cstdint>
#include <vector>

namespace slang::ast {
class CallExpression;
}

namespace sv_cdccheck {

// Ordinals count from the right bound. No result means the function
// has not been proved to consist entirely of positional field copies.
struct FieldCopy {
    int64_t from;
    int64_t to;
    int64_t width;
};
std::vector<FieldCopy> packedProjection(const slang::ast::CallExpression& call);

} // namespace sv_cdccheck
