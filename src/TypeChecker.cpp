#include "TypeChecker.h"
#include <fmt/core.h>

namespace connect {
std::vector<Issue> TypeChecker::check(const ConnectionGraph& graph) const {
    std::vector<Issue> issues;
    for (const auto& conn : graph.connections) {
        if (conn.kind == ConnectionKind::Approximate)
            continue;
        // A packed field has no numeric contract with the entire packet.
        // Test a widened input once, before any replicated sign bits.
        const auto inputWidth = conn.extendedFrom ? conn.extendedFrom : conn.dest.width;
        if (!conn.narrowing && ((conn.sourceBits && conn.sourceBits->width() != conn.source.width) ||
                                (conn.destBits && (conn.destBits->low || conn.destBits->width() != inputWidth))))
            continue;

        const bool fromSigned = conn.source.isSigned;
        const bool toSigned = conn.dest.isSigned;
        const auto extension = graph.signExtends(conn);
        if (extension) {
            if (fromSigned ? (*extension && toSigned) : !*extension)
                continue;
        } else if (fromSigned == toSigned) {
            continue;
        }
        Issue issue;
        issue.type = Issue::Type::TYPE_MISMATCH;
        issue.severity = Issue::Severity::ERROR;
        issue.connection = conn;
        issue.port = conn.source;
        const auto risk = fromSigned ? "negative values can become positive"
                          : toSigned ? "values with the high bit set can become negative"
                                     : "values with the high bit set can increase";
        issue.detail =
            fmt::format("{} ({}) → {} ({}): {}{}", conn.source.fullPath(), fromSigned ? "signed" : "unsigned",
                        conn.dest.fullPath(), toSigned ? "signed" : "unsigned",
                        extension ? (*extension ? "sign-extension, " : "zero-extension, ") : "", risk);
        issues.push_back(std::move(issue));
    }
    return issues;
}
} // namespace connect
