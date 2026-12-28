#pragma once

#include "sv-cdccheck/types.h"
#include "slang/ast/Compilation.h"

namespace sv_cdccheck {

/// Pass 3: Connectivity graph — build FF-to-FF data paths
///
/// Analyzes assignments and data flow to build edges between FFs.
/// An edge from FF_A to FF_B means FF_A's output is used (directly or
/// through combinational logic) as input to FF_B.
class ConnectivityBuilder {
public:
    ConnectivityBuilder(slang::ast::Compilation& compilation, const std::vector<std::unique_ptr<FFNode>>& ff_nodes);

    void analyze();
    /// Collect routes needed to verify synchronizers. Boundary reports
    /// (crossing-source fanout at output ports; every multi-domain port
    /// when a port summary is requested) and full port dependency
    /// tracking are optional for the CLI.
    void analyzeWithRoutes(std::vector<OutputRoute>& outputs, std::vector<CrossingReport>* boundaries,
                           std::vector<PortSummary>* ports, const ClockDatabase* clocks = nullptr,
                           LogicPaths* paths = nullptr);
    void analyzeExtended(std::vector<CrossingReport>& boundaries, std::vector<OutputRoute>& outputs,
                         std::vector<PortSummary>& ports) {
        analyzeWithRoutes(outputs, &boundaries, &ports);
    }
    const std::vector<FFEdge>& getEdges() const;
    /// Transfer the graph without copying lane routes. The caller must keep the FF nodes alive.
    [[nodiscard]] std::vector<FFEdge> releaseEdges();

private:
    slang::ast::Compilation& compilation_;
    const std::vector<std::unique_ptr<FFNode>>& ff_nodes_;
    std::vector<FFEdge> edges_;

    /// Build a map: signal name → FFNode* for quick lookup
    std::unordered_map<std::string, FFNode*> buildFFOutputMap() const;

    /// For each FF, check if its fanin signals include another FF's output
    void findFFtoFFEdges(const std::unordered_map<std::string, FFNode*>& output_map,
                         std::vector<CrossingReport>* boundaries = nullptr,
                         std::vector<OutputRoute>* outputs = nullptr);
};

} // namespace sv_cdccheck
