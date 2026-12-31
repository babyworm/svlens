#pragma once

#include "sv-cdccheck/types.h"

#include "slang/ast/Expression.h"
#include "slang/ast/TimingControl.h"

#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sv_cdccheck {

// The declared indices of a constant bit or part select, including +: and -:.
std::optional<slang::ConstantRange> selectedIndices(const slang::ast::Expression& select,
                                                    const slang::ast::Expression& value);

// What the element or range select `target` selects from.
const slang::ast::Expression& selectedBase(const slang::ast::Expression& target);

// The indices in `target` that are not constant.
std::vector<const slang::ast::Expression*> indicesOf(const slang::ast::Expression& target);

// The bits [first, second) of its variable that a write to `target` can set, in any of the rows that an index
// picks from.
std::optional<std::pair<int64_t, int64_t>> writtenBits(const slang::ast::Expression& target);

// The bits of its variable that the statement of `block` can set by `name`, the one that collectAssignments()
// gives `target`. Loops that count between constants run. None for a statement that svlens cannot follow,
// except for a call: see writtenByCalls().
std::optional<std::vector<std::pair<int64_t, int64_t>>> bitsWrittenAs(const std::string& name,
                                                                      const slang::ast::Expression& target,
                                                                      const slang::ast::Statement& body,
                                                                      const slang::ast::Symbol& block);

// Keep disjoint fields in different rows separate when packing an FF's local bits.
std::vector<std::pair<int64_t, int64_t>> writtenParts(const slang::ast::Expression& target);

// What `expr` reads, in the functions that it calls as well.
std::vector<BitsRead> bitsRead(const slang::ast::Expression& expr);

// The names that it reads there.
struct NameRead {
    std::string name;
    const slang::ast::ValueSymbol* signal;
    std::optional<std::pair<int64_t, int64_t>> bits; // none for a dynamic index and for several rows
    bool own;                                        // the name of the signal or of a member of it, without a path
};
std::vector<NameRead> namesRead(const slang::ast::Expression& expr);

bool levelSensitive(const slang::ast::TimingControl& timing);

// Two memory ports may write the same array from separate clocked blocks.
// Each block then needs a name of its own for all that it writes.
class DynamicWriters {
public:
    explicit DynamicWriters(const slang::ast::Scope& scope) : scope_(scope) {}
    std::string suffix(const slang::ast::Expression& target);

private:
    void scan();
    const slang::ast::Scope& scope_;
    bool scanned_ = false;
    std::unordered_map<const slang::ast::Expression*, std::string> suffixes_;
};

// Only a block writing every bit can own the aggregate FF name. Otherwise
// each fixed slice needs its own name so a read of another slice cannot
// resolve to this block before the bit-aware connectivity walk runs.
class SliceWriters {
public:
    template <class Assignment>
    explicit SliceWriters(const slang::ast::Scope& scope, const std::vector<Assignment>& writes) {
        using EK = slang::ast::ExpressionKind;
        for (const auto& write : writes) {
            if (write.target && (write.target->kind == EK::ElementSelect || write.target->kind == EK::RangeSelect))
                ranges_.try_emplace(write.lhs_name);
        }
        if (ranges_.empty())
            return;
        for (const auto& write : writes)
            if (write.target && ranges_.contains(write.lhs_name))
                record(scope, write.lhs_name, *write.target);
        finish();
    }

    std::string fixedSuffix(const std::string& name, const slang::ast::Expression& target) const;
    std::string suffix(const std::string& name, const slang::ast::Expression& target, DynamicWriters& dynamic) const {
        return dynamic.suffix(target) + fixedSuffix(name, target);
    }

private:
    void record(const slang::ast::Scope& scope, const std::string& name, const slang::ast::Expression& target);
    void finish();
    struct Coverage {
        slang::ConstantRange full;
        std::vector<slang::ConstantRange> parts;
        bool nested = false;
    };
    std::unordered_map<std::string, Coverage> ranges_;
};

} // namespace sv_cdccheck
