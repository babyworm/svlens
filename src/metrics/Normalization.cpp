#include "Normalization.h"

#include <algorithm>
#include <functional>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace metrics {

namespace {

uint64_t mix(uint64_t h, uint64_t v) {
    // boost::hash_combine, widened to 64 bits
    return h ^ (v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2));
}

uint64_t hashStr(const std::string& s) { return std::hash<std::string>{}(s); }

bool isTemp(const ValueRef& ref) { return ref.hier_path.rfind("__t", 0) == 0; }

// Signature with bit positions removed: slices of different lanes of the
// same bus compare equal.
std::string laneSignature(const TransformNode& node) {
    return node.op_kind == TransformNode::Slice ? "stride:" + node.strideKey() : node.signature();
}

// Signal path with generate-array and instance-array indices removed
// ("g[2].t" -> "g[].t", "u[1].o" -> "u[].o"): each entry of such an array
// is one lane, so lane-local signals of different entries compare equal.
// Bit selects are not part of hier_path.
std::string laneSignalPath(const std::string& path) {
    std::string out;
    out.reserve(path.size());
    bool inIndex = false;
    for (char c : path) {
        if (inIndex) {
            if (c == ']') {
                out += c;
                inIndex = false;
            }
            continue;
        }
        out += c;
        inIndex = c == '[';
    }
    return out;
}

} // namespace

NormalizationResult normalizeCone(const TransformGraph& graph,
                                  const std::vector<uint32_t>& coneNodes,
                                  bool enabled,
                                  int laneMinWidth) {
    NormalizationResult result;
    result.enabled = enabled;
    result.lane_min_width = laneMinWidth;

    if (!enabled || coneNodes.empty()) {
        result.normalized_count = static_cast<uint32_t>(coneNodes.size());
        return result;
    }

    // Lane fingerprint: the node's expression tree inside one statement
    // (followed through temporaries, stopping at named signals) with bit
    // positions and generate/instance-array indices erased. Two nodes share
    // a fingerprint only when they compute the same operation on the same
    // named signals and differ at most in which bit-lane or array entry they
    // touch, e.g. y[7:0] = a[7:0] ^ b[7:0] and y[15:8] = a[15:8] ^ b[15:8],
    // or g[0].t & m[7:0] and g[1].t & m[15:8]. Distinct operators on
    // different operands, serial chains and separately named instances do
    // not collapse. The exact fingerprint keeps the bit positions and
    // indices; nodes that agree on it are the same lane computed twice
    // (e.g. two identical width extensions of one operand), not two lanes.
    const std::unordered_set<uint32_t> inCone(coneNodes.begin(), coneNodes.end());
    std::unordered_map<uint32_t, uint64_t> fingerprint;
    std::unordered_map<uint32_t, uint64_t> exact;
    auto tempDrivers = [&](const ValueRef& input) -> const std::vector<uint32_t>* {
        if (!isTemp(input))
            return nullptr;
        auto it = graph.drivers_by_value.find(input.canonical());
        return it == graph.drivers_by_value.end() ? nullptr : &it->second;
    };
    std::vector<std::pair<uint32_t, bool>> stack;
    for (uint32_t start : coneNodes) {
        if (fingerprint.count(start))
            continue;
        stack.push_back({start, false});
        while (!stack.empty()) {
            const auto [id, expanded] = stack.back();
            if (fingerprint.count(id)) {
                stack.pop_back();
                continue;
            }
            const auto& node = graph.nodes[id];
            if (!expanded) {
                stack.back().second = true;
                for (const auto& input : node.inputs)
                    if (auto* ds = tempDrivers(input))
                        for (uint32_t d : *ds)
                            if (inCone.count(d) && !fingerprint.count(d))
                                stack.push_back({d, false});
                continue;
            }
            stack.pop_back();
            uint64_t h = hashStr(laneSignature(node));
            uint64_t e = hashStr(node.signature());
            for (const auto& input : node.inputs) {
                const bool isConst = input.kind == ValueRef::Const;
                uint64_t ih = hashStr(isConst ? "__const" : laneSignalPath(input.hier_path));
                uint64_t ie = hashStr(isConst ? "__const" : input.canonical());
                if (auto* ds = tempDrivers(input)) {
                    ih = ie = hashStr("temp");
                    for (uint32_t d : *ds) {
                        auto it = fingerprint.find(d);
                        ih = mix(ih, it == fingerprint.end() ? 0 : it->second);
                        auto ex = exact.find(d);
                        ie = mix(ie, ex == exact.end() ? 0 : ex->second);
                    }
                }
                h = mix(h, ih);
                e = mix(e, ie);
            }
            fingerprint[id] = h;
            exact[id] = e;
        }
    }

    // Group by (lane signature, fingerprint); keep first-seen order inside
    // the deterministic std::map.
    std::map<std::pair<std::string, uint64_t>, std::vector<uint32_t>> lanes;
    for (uint32_t id : coneNodes)
        lanes[{laneSignature(graph.nodes[id]), fingerprint[id]}].push_back(id);

    uint32_t normalizedCount = 0;
    for (auto& [key, nodeIds] : lanes) {
        std::unordered_set<uint64_t> distinctLanes;
        bool qualifies = true;
        for (auto id : nodeIds) {
            distinctLanes.insert(exact[id]);
            if (graph.nodes[id].bit_width < static_cast<uint32_t>(laneMinWidth))
                qualifies = false;
        }
        qualifies = qualifies && distinctLanes.size() >= 2;
        if (!qualifies) {
            normalizedCount += static_cast<uint32_t>(nodeIds.size());
            continue;
        }
        NormalizationGroup group;
        group.signature = key.first;
        group.multiplicity = static_cast<uint32_t>(nodeIds.size());
        group.representative_width = graph.nodes[nodeIds.front()].bit_width;
        group.collapsed_from = static_cast<uint32_t>(nodeIds.size());
        result.groups.push_back(std::move(group));
        normalizedCount += 1;
    }

    // Sort groups for deterministic output: signature, representative_width, multiplicity
    std::sort(result.groups.begin(), result.groups.end(),
              [](const NormalizationGroup& a, const NormalizationGroup& b) {
                  if (a.signature != b.signature) return a.signature < b.signature;
                  if (a.representative_width != b.representative_width)
                      return a.representative_width < b.representative_width;
                  return a.multiplicity < b.multiplicity;
              });

    result.normalized_count = normalizedCount;
    return result;
}

} // namespace metrics
