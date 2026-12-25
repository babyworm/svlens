#pragma once

#include "sv-cdccheck/types.h"
#include "slang/ast/Compilation.h"

#include <set>
#include <utility>

namespace sv_cdccheck {

/// Latch warning: always_latch detected (not a proper FF for CDC)
struct LatchWarning {
    std::string hier_path;  // instance path where latch was found
    std::string message;
};

/// FF classification error (e.g., multi-clock sensitivity list)
struct FFClassificationError {
    std::string hier_path;
    std::string message;
};

/// Pass 2: FF classification — map every FF to its clock domain
///
/// Detects always_ff and legacy always @(posedge) blocks.
/// Flags always_latch as warnings (not classified as FFs).
class FFClassifier {
public:
    using BlockVariables =
        std::set<std::pair<const slang::ast::ProceduralBlockSymbol*, const slang::ast::ValueSymbol*>>;
    FFClassifier(slang::ast::Compilation& compilation,
                 ClockDatabase& clock_db);

    void analyze();
    /// After crossing detection: recognize the receivers that are shift registers
    /// although a loop, an assign or another scope hides that from analyze().
    void proveShifts(const std::vector<CrossingReport>& crossings, const std::vector<FFEdge>& edges,
                     const std::vector<OutputRoute>& outputs);
    struct ResetUse {
        size_t matches = 0;
        bool polarity_conflict = false;
    };
    // Apply after crossing detection to retain ordinary data and control uses.
    std::unordered_map<std::string, ResetUse> bindSgdcResets();
    const std::vector<std::unique_ptr<FFNode>>& getFFNodes() const;
    std::vector<std::unique_ptr<FFNode>> releaseFFNodes();
    const std::vector<LatchWarning>& getLatchWarnings() const;
    const std::vector<FFClassificationError>& getErrors() const;

private:
    slang::ast::Compilation& compilation_;
    ClockDatabase& clock_db_;
    std::vector<std::unique_ptr<FFNode>> ff_nodes_;
    std::vector<LatchWarning> latch_warnings_;
    std::vector<FFClassificationError> errors_;
    BlockVariables temporaries_; ///< written before each use in their block and read nowhere else: no flops
};

} // namespace sv_cdccheck
