#include "DanglingChecker.h"
#include <fmt/core.h>
#include <unordered_set>

namespace connect {
std::vector<Issue> DanglingChecker::check(const ConnectionGraph& graph) const {
    std::vector<Issue> issues;
    std::unordered_set<std::string> connectedSources;
    for (auto& conn : graph.connections)
        connectedSources.insert(conn.source.fullPath());

    for (auto& port : graph.allPorts) {
        if (port.direction != slang::ast::ArgumentDirection::Out &&
            port.direction != slang::ast::ArgumentDirection::InOut)
            continue;
        // Round 37: top-module ports are connected externally
        // (testbench/parent), so we cannot detect dangling here.
        if (port.instancePath == graph.topModule) continue;
        if (connectedSources.contains(port.fullPath())) continue;
        // Port connected to a local wire (not another instance) is not dangling
        if (graph.connectedPorts.contains(port.fullPath())) continue;
        Issue issue;
        issue.type = Issue::Type::DANGLING_OUTPUT;
        issue.severity = Issue::Severity::WARN;
        issue.port = port;
        if (port.width <= 1)
            issue.detail = fmt::format("{} — not connected", port.fullPath());
        else
            issue.detail = fmt::format("{}[{}:0] — not connected", port.fullPath(), port.width - 1);
        issues.push_back(std::move(issue));
    }
    return issues;
}

std::vector<Issue> UnreadInputChecker::check(const ConnectionGraph& graph) const {
    std::vector<Issue> issues;
    for (const auto& port : graph.allPorts) {
        if (!graph.unreadInputs.contains(port.fullPath()))
            continue;
        Issue issue;
        issue.type = Issue::Type::UNREAD_INPUT;
        issue.severity = Issue::Severity::WARN;
        issue.port = port;
        issue.detail = fmt::format("{} is declared as an input but never referenced", port.fullPath());
        issues.push_back(std::move(issue));
    }
    return issues;
}

std::vector<Issue> UnreadOutputChecker::check(const ConnectionGraph& graph) const {
    std::vector<Issue> issues;
    for (const auto& port : graph.allPorts) {
        const auto it = graph.unreadOutputs.find(port.fullPath());
        if (it == graph.unreadOutputs.end())
            continue;
        Issue issue;
        issue.type = Issue::Type::UNREAD_OUTPUT;
        issue.severity = Issue::Severity::WARN;
        issue.port = port;
        issue.detail = fmt::format("{} is connected to local signal '{}' with no reader", it->first, it->second);
        issues.push_back(std::move(issue));
    }
    return issues;
}
} // namespace connect
