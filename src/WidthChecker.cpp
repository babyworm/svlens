#include "WidthChecker.h"
#include <fmt/core.h>

#include <unordered_map>
#include <unordered_set>

namespace connect {
std::vector<Issue> WidthChecker::check(const ConnectionGraph& graph) const {
    std::vector<Issue> issues;
    auto bits = [](uint64_t width) { return width == 1 ? std::string("1 bit") : fmt::format("{} bits", width); };
    // Reported narrowings: "detail|source" per driver, "detail|source|dest" per row.
    std::unordered_map<std::string, size_t> narrowings;
    std::unordered_set<std::string> extensions;
    auto unpaired = graph.implicitWidthChanges;
    auto report = [&](const Connection& conn, Issue::Severity severity, std::string detail, bool atDest = false) {
        Issue issue;
        issue.type = Issue::Type::WIDTH_MISMATCH;
        issue.severity = severity;
        issue.connection = conn;
        issue.port = atDest ? conn.dest : conn.source;
        issue.detail = std::move(detail);
        issues.push_back(std::move(issue));
    };
    for (auto& conn : graph.connections) {
        if (conn.kind == ConnectionKind::Approximate)
            continue;
        if (!unpaired.empty()) {
            // Matching slices describe only the surviving lanes. They can
            // hide extension at the driver or truncation at the load.
            const auto src = unpaired.find(conn.source.fullPath());
            if (src != unpaired.end() && (!conn.sourceBits || conn.narrowing || src->second.width <= conn.source.width))
                unpaired.erase(src);
            const auto dst = unpaired.find(conn.dest.fullPath());
            if (dst != unpaired.end() && (!conn.destBits || conn.narrowing || dst->second.width <= conn.dest.width))
                unpaired.erase(dst);
        }
        // Ports joined through a narrower net: the source bits above it never
        // reach the destination, whatever the two port widths are.
        // One finding per narrow net, loss and driver: another sink of the
        // same driver adds none, nor does the other direction of an inout
        // pair. A cast is written in one input connection, so each cast is
        // its own finding.
        if (const auto& narrowing = conn.narrowing) {
            auto detail = fmt::format(
                "Truncation: {} → {} through {}net '{}'{}, bits [{}:{}] lost", bits(conn.source.width),
                bits(narrowing->width), narrowing->cast ? fmt::format("a {}-bit cast of ", narrowing->width) : "",
                narrowing->net, narrowing->cast ? fmt::format(" into '{}'", conn.dest.fullPath()) : "",
                conn.source.width - 1, narrowing->width);
            const auto source = conn.source.fullPath();
            const auto dest = conn.dest.fullPath();
            const auto driver = detail + '|' + source;
            auto prior = narrowings.find(driver);
            if (prior == narrowings.end())
                prior = narrowings.find(detail + '|' + dest + '|' + source);
            if (prior == narrowings.end()) {
                narrowings.emplace(driver, issues.size());
                narrowings.emplace(driver + '|' + dest, issues.size());
                report(conn, Issue::Severity::ERROR, std::move(detail));
            } else {
                const size_t index = prior->second;
                if (narrowings.emplace(driver + '|' + dest, index).second)
                    issues[index].relatedPaths.push_back({source, dest});
            }
            continue;
        }
        if (conn.extendedFrom && !extensions.insert(conn.dest.fullPath()).second)
            continue;
        const auto sourceWidth = conn.extendedFrom ? conn.extendedFrom
                                 : conn.sourceBits ? conn.sourceBits->width()
                                                   : conn.source.width;
        const auto destWidth = !conn.extendedFrom && conn.destBits ? conn.destBits->width() : conn.dest.width;
        if (sourceWidth < destWidth && !conn.sourceBits && !conn.destBits && !graph.explicitExtensions.empty()) {
            const auto cast = graph.explicitExtensions.find(conn.dest.fullPath());
            if (cast != graph.explicitExtensions.end() && cast->second.width == sourceWidth &&
                !graph.implicitWidthChanges.contains(conn.source.fullPath()))
                continue;
        }
        if (sourceWidth == destWidth) {
            // Equal endpoints can hide a wider intermediate net. Only padding is dropped.
            if (!graph.implicitWidthChanges.empty() && !conn.sourceBits && !conn.destBits) {
                const auto& changes = graph.implicitWidthChanges;
                const auto src = changes.find(conn.source.fullPath());
                const auto dst = changes.find(conn.dest.fullPath());
                if (src != changes.end() && dst != changes.end() && src->second.width > sourceWidth &&
                    !src->second.net.empty() && src->second.net == dst->second.net)
                    report(conn, Issue::Severity::WARN,
                           fmt::format("Implicit extension: {} → {} on net '{}', then back to {}", bits(sourceWidth),
                                       bits(src->second.width), src->second.net, bits(destWidth)));
                else if (src != changes.end() && dst == changes.end() && src->second.width > sourceWidth)
                    report(conn, conn.source.isSigned ? Issue::Severity::INFO : Issue::Severity::WARN,
                           fmt::format("Implicit extension: {} → {} at '{}'", bits(sourceWidth),
                                       bits(src->second.width), conn.source.fullPath()));
                else if (src == changes.end() && dst != changes.end() && dst->second.dropsOnlyPadding)
                    report(conn, Issue::Severity::WARN,
                           fmt::format("Discarded padding: {} → {} at '{}'", bits(dst->second.width), bits(destWidth),
                                       conn.dest.fullPath()),
                           true);
            }
            continue;
        }
        if (sourceWidth > destWidth)
            report(conn, Issue::Severity::ERROR,
                   fmt::format("Truncation: {} → {}, bits [{}:{}] lost", bits(sourceWidth), bits(destWidth),
                               sourceWidth - 1, destWidth));
        else if (graph.signExtends(conn).value_or(conn.source.isSigned && conn.dest.isSigned))
            report(conn, Issue::Severity::INFO,
                   fmt::format("Sign-extension: {} → {}{}", bits(sourceWidth), bits(destWidth),
                               conn.source.isSigned && conn.dest.isSigned ? " (likely intentional)" : ""));
        else
            report(conn, Issue::Severity::WARN,
                   fmt::format("Zero-extension: {} → {}", bits(sourceWidth), bits(destWidth)));
    }
    // Respect graph filters and avoid fabricating a peer for a local binding.
    if (!unpaired.empty()) {
        for (const auto& port : graph.allPorts) {
            const auto it = unpaired.find(port.fullPath());
            if (it == unpaired.end())
                continue;
            const bool input = port.direction == slang::ast::ArgumentDirection::In;
            const auto from = input ? it->second.width : port.width;
            const auto to = input ? port.width : it->second.width;
            const bool sign = input ? it->second.isSigned : port.isSigned;
            Issue issue;
            issue.type = Issue::Type::WIDTH_MISMATCH;
            issue.port = port;
            issue.severity = from > to && !it->second.dropsOnlyPadding ? Issue::Severity::ERROR
                             : sign                                    ? Issue::Severity::INFO
                                                                       : Issue::Severity::WARN;
            issue.detail = fmt::format("{}: {} → {} at '{}'",
                                       it->second.dropsOnlyPadding ? "Discarded padding"
                                       : from > to                 ? "Truncation"
                                       : sign                      ? "Sign-extension"
                                                                   : "Zero-extension",
                                       bits(from), bits(to), port.fullPath());
            issues.push_back(std::move(issue));
        }
    }
    return issues;
}
} // namespace connect
