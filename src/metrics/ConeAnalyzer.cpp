#include "ConeAnalyzer.h"

#include <algorithm>
#include <limits>
#include <queue>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace metrics {

namespace {

// Data inputs a mux chooses among: inputs are {select, data...}, except for
// an indexed write ({index..., value}), which is one 2:1 choice.
uint64_t muxDataInputs(const TransformNode& node) {
    if (node.op_detail == "indexed_write" || node.inputs.size() < 3)
        return 2;
    return node.inputs.size() - 1;
}

uint64_t gateCostProxy(const TransformNode& node) {
    const uint64_t width = std::min<uint64_t>(std::max<uint32_t>(node.bit_width, 1), 1'000'000);
    switch (node.op_kind) {
    case TransformNode::Alias:
    case TransformNode::Slice:
    case TransformNode::Concat:
    case TransformNode::Replicate:
    case TransformNode::Cast:
    case TransformNode::UnknownOp:
        return 0;
    case TransformNode::Mux: // N data inputs: N-1 2:1 muxes
        return 3 * width * (muxDataInputs(node) - 1);
    case TransformNode::Compare:
        return 3 * width;
    case TransformNode::Unary:
        if (node.op_detail == "plus" || node.op_detail.starts_with("call:"))
            return 0;
        return node.op_detail == "negate" ? 3 * width : width;
    case TransformNode::Binary:
        if (node.op_detail == "mul")
            return 2 * width * width;
        if (node.op_detail == "div" || node.op_detail == "mod" || node.op_detail == "power")
            return 8 * width * width;
        if (node.op_detail == "add" || node.op_detail == "sub")
            return 5 * width;
        if (node.op_detail == "and" || node.op_detail == "or")
            return width;
        if (node.op_detail == "xor" || node.op_detail == "xnor")
            return 2 * width;
        if (node.op_detail.find("shift") != std::string::npos) {
            uint64_t stages = 0;
            for (uint64_t span = 1; span < width; span *= 2)
                ++stages;
            return 3 * width * std::max<uint64_t>(stages, 1);
        }
        return 2 * width;
    }
    return 0;
}

// Logic levels a node adds to a path. Wiring moves or renames bits without
// logic: 0. Unknown (unsupported) nodes add none either: depth is then a
// lower bound. A mux over N data inputs is a balanced tree of 2:1 muxes,
// ceil(log2 N) deep; every other operation is 1.
uint32_t logicLevels(const TransformNode& node) {
    switch (node.op_kind) {
    case TransformNode::Alias:
    case TransformNode::Slice:
    case TransformNode::Concat:
    case TransformNode::Replicate:
    case TransformNode::Cast:
    case TransformNode::UnknownOp:
        return 0;
    case TransformNode::Unary:
        return node.op_detail == "plus" ? 0 : 1;
    case TransformNode::Mux: {
        uint32_t levels = 0;
        for (uint64_t span = 1; span < muxDataInputs(node); span *= 2)
            ++levels;
        return levels;
    }
    default:
        return 1;
    }
}

} // namespace

ConeAnalyzer::ConeAnalyzer(const TransformGraph& graph, int maxDepth)
    : graph_(graph), maxDepth_(maxDepth) {
    for (auto& ff : graph_.flip_flops)
        ffQNames_.insert(ff.q_ref.hier_path);
    // Fanout is per signal: reads of different parts of one signal
    // ("x[7:0]", "x[15:8]") all count as consumers of "x".
    for (const auto& node : graph_.nodes) {
        std::unordered_set<std::string> uniqueInputs;
        for (const auto& input : node.inputs)
            uniqueInputs.insert(input.hier_path);
        for (const auto& key : uniqueInputs)
            ++consumersByValue_[key];
    }
}

uint32_t ConeAnalyzer::fanoutOf(const ValueRef& ref) const {
    if (ref.kind == ValueRef::Const)
        return 0;
    auto it = consumersByValue_.find(ref.hier_path);
    return it == consumersByValue_.end() ? 0 : it->second;
}

ConeSummary ConeAnalyzer::analyzeCone(const ValueRef& root) {
    ConeSummary summary;
    summary.root = root;

    // Walk over signals in order of logic distance from the root: the logic
    // levels (see logicLevels) on the shortest path, wiring counting 0; ties
    // in discovery order. --max-depth N keeps the logic up to N levels from
    // the root, whatever order operands are written in, and any wiring.
    std::unordered_map<std::string, int64_t> distance;
    std::unordered_map<std::string, std::vector<uint32_t>> expandedDrivers;
    std::unordered_set<uint32_t> inCone;
    std::unordered_set<std::string> inputs;
    std::unordered_set<std::string> ffs;
    std::set<uint32_t> events;
    if (root.unsupported_event >= 0)
        events.insert(static_cast<uint32_t>(root.unsupported_event));
    uint32_t approxNodes = 0;
    bool approxRef = root.approximate;

    struct Pending {
        int64_t dist;
        uint64_t seq;
        ValueRef sig;
    };
    auto later = [](const Pending& a, const Pending& b) {
        return a.dist != b.dist ? a.dist > b.dist : a.seq > b.seq;
    };
    std::priority_queue<Pending, std::vector<Pending>, decltype(later)> queue(later);
    uint64_t seq = 0;
    distance.emplace(root.canonical(), 0);
    queue.push({0, seq++, root});
    while (!queue.empty()) {
        const Pending item = queue.top();
        queue.pop();
        const ValueRef& sig = item.sig;
        const std::string key = sig.canonical();
        const int64_t dist = item.dist;
        if (dist != distance[key] || expandedDrivers.count(key))
            continue; // reached again on a shorter path, or already expanded

        auto drivers = graph_.driversOf(sig);
        if (drivers.empty()) {
            // A source: primary input, register output or constant.
            if (sig.kind == ValueRef::Const || sig.hier_path == "__const")
                continue;
            if (ffQNames_.count(sig.hier_path)) {
                if (ffs.insert(sig.hier_path).second) {
                    summary.signal_chain.push_back(sig.hier_path);
                    summary.source_ffs.push_back(sig.hier_path);
                }
                continue;
            }
            if (item.seq == 0 && root.kind == ValueRef::Port)
                continue; // an undriven output is not its own input
            if (sig.hier_path.rfind("__", 0) == 0)
                continue;
            if (inputs.insert(sig.hier_path).second)
                summary.signal_chain.push_back(sig.hier_path);
            continue;
        }

        std::vector<uint32_t> kept;
        for (uint32_t id : drivers) {
            const auto& node = graph_.nodes[id];
            const int64_t at = dist + logicLevels(node);
            if (inCone.count(id)) { // also drives a signal reached earlier
                kept.push_back(id);
                continue;
            }
            if (at > maxDepth_) {
                if (!summary.depth_limited)
                    summary.depth_cut_node = static_cast<int32_t>(id);
                summary.depth_limited = true;
                continue;
            }
            kept.push_back(id);
            inCone.insert(id);
            summary.cone_nodes.push_back(id);
            if (node.approximate)
                ++approxNodes;
            if (node.unsupported_event >= 0)
                events.insert(static_cast<uint32_t>(node.unsupported_event));
            if (node.output.unsupported_event >= 0)
                events.insert(static_cast<uint32_t>(node.output.unsupported_event));
            for (const auto& input : node.inputs) {
                if (input.approximate)
                    approxRef = true;
                if (input.unsupported_event >= 0)
                    events.insert(static_cast<uint32_t>(input.unsupported_event));
                auto [it, fresh] = distance.try_emplace(input.canonical(), at);
                if (fresh || at < it->second) {
                    it->second = at;
                    queue.push({at, seq++, input});
                }
            }
        }
        expandedDrivers.emplace(key, std::move(kept));
    }

    // Logic depth is the longest path, computed bottom-up over the cone:
    // depth(node) = (wiring ? 0 : 1) + max depth of the nodes driving its
    // inputs. Iterative, so long unrolled chains cannot exhaust the stack.
    enum : uint8_t { Unvisited = 0, Active, Done };
    std::unordered_map<uint32_t, uint8_t> state;
    std::unordered_map<uint32_t, uint32_t> nodeDepth;
    auto driversOfInput = [&](const ValueRef& input) -> const std::vector<uint32_t>* {
        auto it = expandedDrivers.find(input.canonical());
        return it == expandedDrivers.end() ? nullptr : &it->second;
    };
    std::vector<std::pair<uint32_t, bool>> stack;
    for (uint32_t start : summary.cone_nodes) {
        if (state[start] != Unvisited)
            continue;
        stack.push_back({start, false});
        while (!stack.empty()) {
            const auto [id, expanded] = stack.back();
            const auto& node = graph_.nodes[id];
            if (!expanded) {
                if (state[id] != Unvisited) {
                    stack.pop_back();
                    continue;
                }
                state[id] = Active;
                stack.back().second = true;
                for (const auto& input : node.inputs)
                    if (auto* ds = driversOfInput(input))
                        for (uint32_t d : *ds)
                            if (state[d] == Unvisited)
                                stack.push_back({d, false});
                continue;
            }
            stack.pop_back();
            uint32_t best = 0;
            for (const auto& input : node.inputs)
                if (auto* ds = driversOfInput(input))
                    for (uint32_t d : *ds)
                        if (state[d] == Done) // an Active driver closes a loop
                            best = std::max(best, nodeDepth[d]);
            nodeDepth[id] = best + logicLevels(node);
            state[id] = Done;
        }
    }
    if (auto* ds = driversOfInput(root))
        for (uint32_t d : *ds)
            summary.logic_depth_est = std::max(summary.logic_depth_est, nodeDepth[d]);

    // Which source registers have a logic level between them and the root:
    // walk down from the root, noting whether a logic node was passed.
    if (!summary.source_ffs.empty()) {
        std::unordered_set<std::string> seen[2]; // reached without / with logic above
        std::vector<std::pair<ValueRef, bool>> work{{root, false}};
        while (!work.empty()) {
            auto [sig, viaLogic] = std::move(work.back());
            work.pop_back();
            const std::string key = sig.canonical();
            if (!seen[viaLogic].insert(key).second)
                continue;
            auto* ds = driversOfInput(sig);
            if (!ds) {
                if (viaLogic && ffs.count(sig.hier_path))
                    summary.source_ffs_through_logic.insert(sig.hier_path);
                continue;
            }
            for (uint32_t d : *ds) {
                const auto& node = graph_.nodes[d];
                const bool below = viaLogic || logicLevels(node) > 0;
                for (const auto& input : node.inputs)
                    work.push_back({input, below});
            }
        }
    }

    summary.raw_node_count = static_cast<uint32_t>(summary.cone_nodes.size());
    summary.source_input_count = static_cast<uint32_t>(inputs.size());
    summary.source_ff_count = static_cast<uint32_t>(ffs.size());
    summary.approximate_node_count = approxNodes;
    summary.unsupported_events.assign(events.begin(), events.end());
    summary.approximate = approxNodes > 0 || approxRef || summary.depth_limited || !events.empty();

    std::unordered_set<std::string> uniqueSigs;
    for (auto nodeId : summary.cone_nodes) {
        auto& node = graph_.nodes[nodeId];
        uniqueSigs.insert(node.signature());
        const auto cost = gateCostProxy(node);
        summary.gate_cost_proxy = cost > std::numeric_limits<uint64_t>::max() - summary.gate_cost_proxy
                                      ? std::numeric_limits<uint64_t>::max()
                                      : summary.gate_cost_proxy + cost;
        summary.max_fanout = std::max(summary.max_fanout, fanoutOf(node.output));
        for (const auto& input : node.inputs)
            summary.max_fanout = std::max(summary.max_fanout, fanoutOf(input));
    }
    summary.unique_transform_count = static_cast<uint32_t>(uniqueSigs.size());

    return summary;
}

void annotateUnsupportedRoots(TransformGraph& graph) {
    if (graph.unsupported_events.empty())
        return;

    // Events are reached through the nodes and references linked to them.
    const auto linked = [](const ValueRef& v) { return v.unsupported_event >= 0; };
    const bool anyLinked =
        std::any_of(graph.nodes.begin(), graph.nodes.end(),
                    [&](const TransformNode& n) {
                        return n.unsupported_event >= 0 || linked(n.output) ||
                               std::any_of(n.inputs.begin(), n.inputs.end(), linked);
                    }) ||
        std::any_of(graph.roots.begin(), graph.roots.end(), linked);
    if (anyLinked) {
        ConeAnalyzer analyzer(graph, std::numeric_limits<int>::max());
        for (const auto& root : graph.roots) {
            const std::string id =
                std::string(root.kind == ValueRef::Port ? "output:" : "ff_d:") + root.base_name;
            for (uint32_t e : analyzer.analyzeCone(root).unsupported_events)
                graph.unsupported_events[e].roots.push_back(id);
        }
    }

    for (auto& evt : graph.unsupported_events)
        finishUnsupportedDetail(evt);
}

void finishUnsupportedDetail(UnsupportedEvent& evt) {
    constexpr size_t kMaxListedRoots = 10;
    std::sort(evt.roots.begin(), evt.roots.end());
    evt.roots.erase(std::unique(evt.roots.begin(), evt.roots.end()), evt.roots.end());
    if (!evt.source_loc.empty())
        evt.detail += " at " + evt.source_loc;
    if (evt.roots.empty())
        return;
    evt.detail += "; affects roots: ";
    for (size_t i = 0; i < evt.roots.size() && i < kMaxListedRoots; ++i) {
        if (i)
            evt.detail += ", ";
        evt.detail += evt.roots[i];
    }
    if (evt.roots.size() > kMaxListedRoots)
        evt.detail += ", ... (" + std::to_string(evt.roots.size() - kMaxListedRoots) + " more)";
}

} // namespace metrics
