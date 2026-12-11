#include "WidthChecker.h"
#include <fmt/core.h>

#include <unordered_set>

namespace connect {
std::vector<Issue> WidthChecker::check(const ConnectionGraph& graph) const {
    std::vector<Issue> issues;
    auto bits = [](uint64_t width) { return width == 1 ? std::string("1 bit") : fmt::format("{} bits", width); };
    std::unordered_set<std::string> narrowings; // details already reported
    auto report = [&](const Connection& conn, Issue::Severity severity, std::string detail) {
        Issue issue;
        issue.type = Issue::Type::WIDTH_MISMATCH;
        issue.severity = severity;
        issue.connection = conn;
        issue.port = conn.source;
        issue.detail = std::move(detail);
        issues.push_back(std::move(issue));
    };
    for (auto& conn : graph.connections) {
        if (conn.kind == ConnectionKind::Approximate)
            continue;
        // Ports joined through a narrower net: the source bits above it never
        // reach the destination, whatever the two port widths are.
        // One finding per narrow net and loss: another sink, or the other
        // direction of an inout, through the same net adds none. A cast is
        // written in one input connection, so each cast is its own finding.
        if (const auto& narrowing = conn.narrowing) {
            auto detail = fmt::format("Truncation: {} → {} through {}net '{}'{}, bits [{}:{}] lost",
                                      bits(conn.source.width), bits(narrowing->width),
                                      narrowing->cast ? fmt::format("a {}-bit cast of ", narrowing->width) : "",
                                      narrowing->net,
                                      narrowing->cast ? fmt::format(" into '{}'", conn.dest.fullPath()) : "",
                                      conn.source.width - 1, narrowing->width);
            if (narrowings.insert(detail).second)
                report(conn, Issue::Severity::ERROR, std::move(detail));
            continue;
        }
        const auto sourceWidth = conn.sourceBits ? conn.sourceBits->width() : conn.source.width;
        const auto destWidth = conn.destBits ? conn.destBits->width() : conn.dest.width;
        if (sourceWidth == destWidth)
            continue;
        if (sourceWidth > destWidth)
            report(conn, Issue::Severity::ERROR,
                   fmt::format("Truncation: {} → {}, bits [{}:{}] lost", bits(sourceWidth), bits(destWidth),
                               sourceWidth - 1, destWidth));
        else if (conn.source.isSigned && conn.dest.isSigned)
            report(conn, Issue::Severity::INFO,
                   fmt::format("Sign-extension: {} → {} (likely intentional)", bits(sourceWidth), bits(destWidth)));
        else
            report(conn, Issue::Severity::WARN, fmt::format("Zero-extension: {} → {}", bits(sourceWidth), bits(destWidth)));
    }
    return issues;
}
} // namespace connect
