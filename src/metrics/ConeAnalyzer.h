#pragma once

#include "TransformGraph.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace metrics {

struct ConeSummary {
    ValueRef root;
    uint32_t raw_node_count = 0;
    // Longest chain of logic levels (operators, muxes, compares, calls)
    // from any cone source to the root; a mux over N data inputs counts
    // ceil(log2 N). Wiring (assign/port aliases, slices, concatenations,
    // replications, casts) adds no depth.
    uint32_t logic_depth_est = 0;
    uint32_t max_fanout = 0;
    uint64_t gate_cost_proxy = 0;
    uint32_t unique_transform_count = 0;
    uint32_t repeated_lane_group_count = 0;
    uint32_t normalized_transform_count = 0;
    uint32_t approximate_node_count = 0;
    uint32_t source_ff_count = 0;
    uint32_t source_input_count = 0;
    // True when the metrics are lower bounds: the cone holds an approximate
    // node or reference, reaches an unsupported construct, or was cut by
    // --max-depth.
    bool approximate = false;
    bool depth_limited = false;

    // Nodes belonging to this cone (indices into TransformGraph::nodes),
    // nearest to the root first.
    std::vector<uint32_t> cone_nodes;

    // Source signals (primary inputs and register outputs) feeding the
    // cone, in discovery order.
    std::vector<std::string> signal_chain;

    // Indices into TransformGraph::unsupported_events reached by the cone.
    std::vector<uint32_t> unsupported_events;
};

class ConeAnalyzer {
public:
    // maxDepth bounds the backward traversal in logic levels (the unit of
    // logic_depth_est, wiring counting 0): logic more than maxDepth levels
    // from the root on its shortest path is left out, and the cone is
    // marked approximate and depth_limited.
    ConeAnalyzer(const TransformGraph& graph, int maxDepth);

    ConeSummary analyzeCone(const ValueRef& root);

private:
    // Nodes in the whole graph that read `ref`'s signal; 0 for constants.
    uint32_t fanoutOf(const ValueRef& ref) const;

    const TransformGraph& graph_;
    int maxDepth_;
    std::unordered_set<std::string> ffQNames_;
    std::unordered_map<std::string, uint32_t> consumersByValue_; // by hier_path
};

// Records, on every unsupported event, the roots whose full cone reaches it,
// and folds the location and those roots into the event detail.
void annotateUnsupportedRoots(TransformGraph& graph);

} // namespace metrics
