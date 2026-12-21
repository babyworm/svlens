#include "ExpectChecker.h"
#include "GlobUtil.h"
#include <fmt/core.h>
#include <stdexcept>
#include <unordered_map>
#include <yaml-cpp/yaml.h>

namespace connect {

namespace {

[[noreturn]] void badSpec(const std::string& path, const std::string& why) {
    throw std::runtime_error(fmt::format("--expect '{}': {}", path, why));
}

std::vector<ExpectRule> loadRules(const YAML::Node& list, const std::string& path, const std::string& section) {
    std::vector<ExpectRule> rules;
    if (!list || list.IsNull()) // section absent, or present but empty
        return rules;
    if (!list.IsSequence())
        badSpec(path, fmt::format("'{}' must be a list of {{from, to}} entries", section));
    size_t index = 0;
    for (const auto& node : list) {
        ++index;
        const auto where = fmt::format("'{}' entry #{}", section, index);
        if (!node.IsMap())
            badSpec(path, where + " is not a mapping");
        ExpectRule rule;
        bool haveFrom = false;
        bool haveTo = false;
        for (const auto& field : node) {
            const auto key = field.first.as<std::string>();
            if (key != "from" && key != "to")
                badSpec(path, fmt::format("{} has unknown key '{}' (allowed: from, to)", where, key));
            if (!field.second.IsScalar() || field.second.as<std::string>().empty())
                badSpec(path, fmt::format("{} key '{}' must be a non-empty string", where, key));
            (key == "from" ? rule.from : rule.to) = field.second.as<std::string>();
            (key == "from" ? haveFrom : haveTo) = true;
        }
        if (!haveFrom || !haveTo)
            badSpec(path, fmt::format("{} is missing '{}'", where, haveFrom ? "to" : "from"));
        rules.push_back(std::move(rule));
    }
    return rules;
}

} // namespace

ExpectSpec loadExpectSpec(const std::string& yamlPath) {
    YAML::Node root;
    try {
        root = YAML::LoadFile(yamlPath);
    } catch (const YAML::BadFile&) {
        badSpec(yamlPath, "cannot open file");
    } catch (const YAML::Exception& e) {
        badSpec(yamlPath, std::string("YAML parse error: ") + e.what());
    }
    if (!root.IsMap())
        badSpec(yamlPath, "expected a mapping with 'expected:' and/or 'forbidden:' lists");
    for (const auto& entry : root) {
        const auto key = entry.first.as<std::string>();
        if (key != "expected" && key != "forbidden")
            badSpec(yamlPath, fmt::format("unknown top-level key '{}' (allowed: expected, forbidden)", key));
    }
    if (!root["expected"] && !root["forbidden"])
        badSpec(yamlPath, "has neither an 'expected:' nor a 'forbidden:' list");

    ExpectSpec spec;
    spec.expected = loadRules(root["expected"], yamlPath, "expected");
    spec.forbidden = loadRules(root["forbidden"], yamlPath, "forbidden");
    // A spec with no rules checks nothing, so the gate would pass silently.
    if (spec.expected.empty() && spec.forbidden.empty())
        badSpec(yamlPath, "defines no rules: both 'expected:' and 'forbidden:' are empty");
    return spec;
}

ExpectChecker::ExpectChecker(const std::string& yamlPath) : ExpectChecker(loadExpectSpec(yamlPath)) {}

ExpectChecker::ExpectChecker(ExpectSpec spec)
    : expected_(std::move(spec.expected)), forbidden_(std::move(spec.forbidden)) {}

ExpectChecker::ExpectChecker(const std::vector<sv_cdccheck::SgdcPath>& paths, std::string file)
    : sgdcFile_(std::move(file)), paths_(paths) {}

std::vector<Issue> ExpectChecker::check(const ConnectionGraph& graph) const {
    std::vector<Issue> issues;

    if (!paths_.empty()) {
        using slang::ast::ArgumentDirection;
        std::unordered_map<std::string, const PortInfo*> ports;
        for (const auto& port : graph.allPorts)
            ports.emplace(port.fullPath(), &port);
        // A connected input with no peer edge may be bound to a complex
        // expression. It cannot establish absence of a forbidden path.
        std::unordered_map<std::string, const Connection*> incoming;
        for (const auto& edge : graph.connections) {
            auto [it, added] = incoming.emplace(edge.dest.fullPath(), &edge);
            if (!added)
                it->second = nullptr;
        }
        for (const auto& rule : paths_) {
            auto fail = [&](const std::string& why) {
                throw std::runtime_error(fmt::format("--sgdc '{}': line {}: {}", sgdcFile_, rule.line, why));
            };
            auto endpoint = [&](const std::string& name, ArgumentDirection direction) {
                const auto it = ports.find(name);
                if (it == ports.end() || it->second->instancePath == graph.topModule)
                    fail("unknown or unsupported instance port '" + name + "'");
                if (it->second->direction != direction)
                    fail("wrong direction for instance port '" + name + "'");
                return it->second;
            };
            const auto* from = endpoint(rule.from, ArgumentDirection::Out);
            endpoint(rule.to, ArgumentDirection::In);
            const Connection* match = nullptr;
            auto uncertain = [&]() { fail("uncertain path " + rule.from + " -> " + rule.to); };
            if (const auto it = incoming.find(rule.to); it != incoming.end()) {
                const auto* edge = it->second;
                if (!edge || edge->kind != ConnectionKind::Direct || edge->narrowing || edge->extendedFrom ||
                    !edge->source.width || edge->source.width != edge->dest.width ||
                    (edge->sourceBits && edge->sourceBits->width() != edge->source.width) ||
                    (edge->destBits && edge->destBits->width() != edge->dest.width))
                    uncertain();
                if (edge->source.fullPath() == rule.from)
                    match = edge;
            } else if (graph.connectedPorts.contains(rule.to) && !graph.tieOffPorts.contains(rule.to)) {
                uncertain();
            }
            if (rule.required == bool(match))
                continue;
            Issue issue;
            issue.type = rule.required ? Issue::Type::EXPECT_MISSING : Issue::Type::EXPECT_FORBIDDEN;
            issue.severity = Issue::Severity::ERROR;
            issue.port = *from;
            issue.sgdcTarget = rule.to;
            if (match)
                issue.connection = *match;
            issue.detail = fmt::format("{}: {} -> {} (SGDC line {})",
                                       rule.required ? "Required path not found" : "Forbidden path found", rule.from,
                                       rule.to, rule.line);
            issues.push_back(std::move(issue));
        }
        return issues;
    }

    // Check expected connections: each rule must match at least one connection
    for (const auto& rule : expected_) {
        bool found = false;
        for (const auto& conn : graph.connections) {
            if (globMatch(rule.from, conn.source.fullPath()) &&
                globMatch(rule.to, conn.dest.fullPath())) {
                found = true;
                break;
            }
        }
        if (!found) {
            Issue issue;
            issue.type = Issue::Type::EXPECT_MISSING;
            issue.severity = Issue::Severity::ERROR;
            issue.port = {};
            issue.port.instancePath = "expect";
            issue.port.portName = rule.from;
            issue.port.direction = slang::ast::ArgumentDirection::Out;
            issue.detail = fmt::format(
                "Expected connection not found: {} -> {}", rule.from, rule.to);
            issues.push_back(std::move(issue));
        }
    }

    // Check forbidden connections: no connection may match any forbidden rule
    for (const auto& conn : graph.connections) {
        for (const auto& rule : forbidden_) {
            if (globMatch(rule.from, conn.source.fullPath()) &&
                globMatch(rule.to, conn.dest.fullPath())) {
                Issue issue;
                issue.type = Issue::Type::EXPECT_FORBIDDEN;
                issue.severity = Issue::Severity::ERROR;
                issue.port = conn.source;
                issue.connection = conn;
                issue.detail = fmt::format(
                    "Forbidden connection found: {} -> {} (matches rule {} -> {})",
                    conn.source.fullPath(), conn.dest.fullPath(),
                    rule.from, rule.to);
                issues.push_back(std::move(issue));
                break; // one issue per connection is enough
            }
        }
    }

    return issues;
}

} // namespace connect
