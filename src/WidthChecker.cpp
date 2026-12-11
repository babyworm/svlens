#include "WidthChecker.h"
#include <fmt/core.h>

namespace connect {
std::vector<Issue> WidthChecker::check(const ConnectionGraph& graph) const {
    std::vector<Issue> issues;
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
        if (const auto& narrowing = conn.narrowing) {
            report(conn, Issue::Severity::ERROR,
                   fmt::format("Truncation: {} bits → {} bits through {}net '{}', bits [{}:{}] lost",
                               conn.source.width, narrowing->width,
                               narrowing->cast ? fmt::format("a {}-bit cast of ", narrowing->width) : "",
                               narrowing->net, conn.source.width - 1, narrowing->width));
            continue;
        }
        const auto sourceWidth = conn.sourceBits ? conn.sourceBits->width() : conn.source.width;
        const auto destWidth = conn.destBits ? conn.destBits->width() : conn.dest.width;
        if (sourceWidth == destWidth)
            continue;
        if (sourceWidth > destWidth)
            report(conn, Issue::Severity::ERROR,
                   fmt::format("Truncation: {} bits → {} bits, bits [{}:{}] lost", sourceWidth, destWidth,
                               sourceWidth - 1, destWidth));
        else if (conn.source.isSigned && conn.dest.isSigned)
            report(conn, Issue::Severity::INFO,
                   fmt::format("Sign-extension: {} bits → {} bits (likely intentional)", sourceWidth, destWidth));
        else
            report(conn, Issue::Severity::WARN, fmt::format("Zero-extension: {} bits → {} bits", sourceWidth, destWidth));
    }
    return issues;
}
} // namespace connect
