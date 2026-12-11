#include "TraceEngine.h"
#include "GlobUtil.h"

#include <fmt/core.h>
#include <optional>
#include <queue>
#include <sstream>
#include <unordered_set>

namespace connect {

TraceEngine::TraceEngine(const ConnectionGraph& graph) : graph_(graph) {
    // Build adjacency indices for O(degree) BFS
    for (const auto& conn : graph_.connections) {
        fwdIndex_[conn.source.instancePath].push_back(&conn);
        revIndex_[conn.dest.instancePath].push_back(&conn);
    }
}

std::vector<TraceHop> TraceEngine::traceFanOut(const std::string& portPattern,
                                                int maxDepth) const {
    return trace(portPattern, maxDepth, true);
}

std::vector<TraceHop> TraceEngine::traceFanIn(const std::string& portPattern,
                                               int maxDepth) const {
    return trace(portPattern, maxDepth, false);
}

// Breadth-first from every connection whose near end (source for fan-out,
// dest for fan-in) matches the pattern; through an instance, continue only
// with the ports whose dependence on the port reached is possible. The hops
// come back in pre-order, each right after the hop that reached it, so
// formatTrace's indentation shows the real parent.
std::vector<TraceHop> TraceEngine::trace(const std::string& portPattern, int maxDepth, bool fanOut) const {
    const auto& index = fanOut ? fwdIndex_ : revIndex_;
    auto nearEnd = [fanOut](const Connection& c) -> const PortInfo& { return fanOut ? c.source : c.dest; };
    auto farEnd = [fanOut](const Connection& c) -> const PortInfo& { return fanOut ? c.dest : c.source; };

    std::vector<TraceHop> hops;
    std::vector<std::vector<size_t>> children;
    std::vector<size_t> roots;
    std::unordered_set<std::string> visited;
    struct Step {
        const PortInfo* reached; // far end of the hop, inside the next instance
        int depth;
        size_t hop;
    };
    std::queue<Step> frontier;
    auto add = [&](const Connection& conn, int depth, std::optional<size_t> parent) {
        if (!visited.insert(conn.source.fullPath() + "->" + conn.dest.fullPath()).second)
            return;
        hops.push_back({conn, depth});
        children.emplace_back();
        (parent ? children[*parent] : roots).push_back(hops.size() - 1);
        frontier.push({&farEnd(conn), depth + 1, hops.size() - 1});
    };

    for (const auto& conn : graph_.connections)
        if (globMatch(portPattern, nearEnd(conn).fullPath()))
            add(conn, 0, std::nullopt);

    while (!frontier.empty()) {
        const auto [reached, depth, hop] = frontier.front();
        frontier.pop();
        if (depth > maxDepth)
            continue;
        auto it = index.find(reached->instancePath);
        if (it == index.end())
            continue;
        // An output with no entry (unknown dependence) is followed; a known
        // one only if its set has the input. The instance and the reached
        // port are looked up once per step: a wide instance has inputs x
        // outputs candidate pairs.
        const auto deps = graph_.portDependencies.find(reached->instancePath);
        if (deps == graph_.portDependencies.end()) {
            for (const auto* conn : it->second)
                add(*conn, depth, hop);
            continue;
        }
        const auto& known = deps->second;
        const auto reachedBit = fanOut ? known.inputBit.find(reached->portName) : known.inputBit.end();
        const auto reachedOut = fanOut ? known.outputs.end() : known.outputs.find(reached->portName);
        for (const auto* conn : it->second) {
            const auto out = fanOut ? known.outputs.find(conn->source.portName) : reachedOut;
            const auto bit = fanOut || out == known.outputs.end() ? reachedBit
                                                                    : known.inputBit.find(conn->dest.portName);
            if (out == known.outputs.end() ||
                (bit != known.inputBit.end() && PortDependencies::has(out->second, bit->second)))
                add(*conn, depth, hop);
        }
    }

    std::vector<TraceHop> ordered;
    ordered.reserve(hops.size());
    std::vector<size_t> stack(roots.rbegin(), roots.rend());
    while (!stack.empty()) {
        const auto hop = stack.back();
        stack.pop_back();
        ordered.push_back(hops[hop]);
        stack.insert(stack.end(), children[hop].rbegin(), children[hop].rend());
    }
    return ordered;
}

std::string TraceEngine::formatTrace(const std::vector<TraceHop>& hops,
                                      const std::string& pattern,
                                      bool fanOut) {
    std::ostringstream os;

    if (fanOut) {
        os << "=== Fan-Out Trace: " << pattern << " ===\n";
    } else {
        os << "=== Fan-In Trace: " << pattern << " ===\n";
    }

    if (hops.empty()) {
        os << "  (no connections found)\n";
        return os.str();
    }

    for (const auto& hop : hops) {
        // Indentation: 2 spaces per depth level, plus base 2 spaces
        std::string indent(2 + static_cast<size_t>(hop.depth) * 2, ' ');

        const auto& src = hop.connection.source;
        const auto& dst = hop.connection.dest;

        if (fanOut) {
            os << indent
               << src.fullPath() << " [" << src.width << "b]"
               << " -> "
               << dst.fullPath() << " [" << dst.width << "b]";
        } else {
            os << indent
               << dst.fullPath() << " [" << dst.width << "b]"
               << " <- "
               << src.fullPath() << " [" << src.width << "b]";
        }

        // Width mismatch warning
        if (hop.connection.kind != ConnectionKind::Approximate &&
            src.width != dst.width) {
            os << "  \u26a0 " << src.width << "b\u2192" << dst.width << "b";
        }

        os << "\n";
    }

    return os.str();
}

} // namespace connect
