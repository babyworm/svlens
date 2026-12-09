#include "ConeAnalyzer.h"

#include <algorithm>
#include <deque>
#include <limits>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace metrics {

namespace {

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
    case TransformNode::Mux:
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

// Wiring moves or renames bits without logic, so it adds no logic depth.
// Unknown (unsupported) nodes add none either: depth is then a lower bound.
bool isWiring(const TransformNode& node) {
    switch (node.op_kind) {
    case TransformNode::Alias:
    case TransformNode::Slice:
    case TransformNode::Concat:
    case TransformNode::Replicate:
    case TransformNode::Cast:
    case TransformNode::UnknownOp:
        return true;
    case TransformNode::Unary:
        return node.op_detail == "plus";
    default:
        return false;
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

    // Breadth-first walk over signals. Each signal is reached at its
    // shortest node distance from the root, so the --max-depth cut does not
    // depend on the order operands are written in.
    std::unordered_map<std::string, int> distance;
    std::unordered_map<std::string, std::vector<uint32_t>> expandedDrivers;
    std::unordered_set<uint32_t> inCone;
    std::unordered_set<std::string> inputs;
    std::unordered_set<std::string> ffs;
    std::set<uint32_t> events;
    uint32_t approxNodes = 0;
    bool approxRef = root.approximate;

    std::deque<ValueRef> queue;
    distance.emplace(root.canonical(), 0);
    queue.push_back(root);
    while (!queue.empty()) {
        const ValueRef sig = std::move(queue.front());
        queue.pop_front();
        const std::string key = sig.canonical();
        const int dist = distance[key];

        auto drivers = graph_.driversOf(sig);
        if (drivers.empty()) {
            // A source: primary input, register output or constant.
            if (sig.kind == ValueRef::Const || sig.hier_path == "__const")
                continue;
            if (ffQNames_.count(sig.hier_path)) {
                if (ffs.insert(sig.hier_path).second)
                    summary.signal_chain.push_back(sig.hier_path);
                continue;
            }
            if (dist == 0 && root.kind == ValueRef::Port)
                continue; // an undriven output is not its own input
            if (sig.hier_path.rfind("__", 0) == 0)
                continue;
            if (inputs.insert(sig.hier_path).second)
                summary.signal_chain.push_back(sig.hier_path);
            continue;
        }
        if (dist >= maxDepth_) {
            summary.depth_limited = true;
            continue;
        }

        for (uint32_t id : drivers) {
            if (!inCone.insert(id).second)
                continue;
            summary.cone_nodes.push_back(id);
            const auto& node = graph_.nodes[id];
            if (node.approximate)
                ++approxNodes;
            if (node.unsupported_event >= 0)
                events.insert(static_cast<uint32_t>(node.unsupported_event));
            for (const auto& input : node.inputs) {
                if (input.approximate)
                    approxRef = true;
                if (distance.emplace(input.canonical(), dist + 1).second)
                    queue.push_back(input);
            }
        }
        expandedDrivers.emplace(key, std::move(drivers));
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
            nodeDepth[id] = best + (isWiring(node) ? 0 : 1);
            state[id] = Done;
        }
    }
    if (auto* ds = driversOfInput(root))
        for (uint32_t d : *ds)
            summary.logic_depth_est = std::max(summary.logic_depth_est, nodeDepth[d]);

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

    const bool anyLinkedNode =
        std::any_of(graph.nodes.begin(), graph.nodes.end(),
                    [](const TransformNode& n) { return n.unsupported_event >= 0; });
    if (anyLinkedNode) {
        ConeAnalyzer analyzer(graph, std::numeric_limits<int>::max());
        for (const auto& root : graph.roots) {
            const std::string id =
                std::string(root.kind == ValueRef::Port ? "output:" : "ff_d:") + root.base_name;
            for (uint32_t e : analyzer.analyzeCone(root).unsupported_events)
                graph.unsupported_events[e].roots.push_back(id);
        }
    }

    constexpr size_t kMaxListedRoots = 10;
    for (auto& evt : graph.unsupported_events) {
        std::sort(evt.roots.begin(), evt.roots.end());
        evt.roots.erase(std::unique(evt.roots.begin(), evt.roots.end()), evt.roots.end());
        if (!evt.source_loc.empty())
            evt.detail += " at " + evt.source_loc;
        if (evt.roots.empty())
            continue;
        evt.detail += "; affects roots: ";
        for (size_t i = 0; i < evt.roots.size() && i < kMaxListedRoots; ++i) {
            if (i)
                evt.detail += ", ";
            evt.detail += evt.roots[i];
        }
        if (evt.roots.size() > kMaxListedRoots)
            evt.detail += ", ... (" + std::to_string(evt.roots.size() - kMaxListedRoots) + " more)";
    }
}

} // namespace metrics
