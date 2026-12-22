#include "ExpectChecker.h"
#include "GlobUtil.h"
#include <fmt/core.h>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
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
        // A copy may generate an additional transitive edge to the same
        // sink. Distinguish it from two outputs driving the same signal.
        std::unordered_map<std::string, std::vector<const Connection*>> incoming;
        for (const auto& edge : graph.connections)
            incoming[edge.dest.fullPath()].push_back(&edge);
        std::unordered_map<std::string, std::string> driven;
        for (const auto& [name, signal] : graph.pathBindings) {
            if (ports.at(name)->direction != ArgumentDirection::Out)
                continue;
            auto [it, unique] = driven.emplace(signal, name);
            if (!unique)
                it->second.clear();
        }
        // A transformed input can appear at the same sink as the
        // requested output. Only set it aside when the output itself is
        // the unique whole-wire driver. This never proves a path across
        // the transformation.
        auto inputDrivers = [&](const PortInfo& from) {
            std::unordered_set<std::string> result;
            const auto deps = graph.portDependencies.find(from.instancePath);
            if (deps == graph.portDependencies.end())
                return result;
            const auto out = deps->second.outputs.find(from.portName);
            if (out == deps->second.outputs.end())
                return result;
            for (const auto& [name, bit] : deps->second.inputBit) {
                if (!PortDependencies::has(out->second, bit))
                    continue;
                const auto path = from.instancePath + "." + name;
                const auto input = graph.pathBindings.find(path);
                if (input == graph.pathBindings.end() || ports.at(path)->direction != ArgumentDirection::In)
                    continue;
                const auto src = driven.find(input->second);
                if (src != driven.end() && !src->second.empty() && src->second != from.fullPath())
                    result.insert(src->second);
            }
            return result;
        };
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
            const auto upstream = inputDrivers(*from);
            const Connection* match = nullptr;
            auto uncertain = [&]() { fail("uncertain path " + rule.from + " -> " + rule.to); };
            std::unordered_set<std::string> seen;
            std::unordered_map<std::string, const Connection*> projected;
            auto sink = rule.to;
            while (true) {
                if (!seen.insert(sink).second)
                    uncertain();
                const auto binding = graph.pathBindings.find(sink);
                // A local assignment can contend with a second driver
                // without either being proven active for MULTIPLE_DRIVERS.
                std::string net = binding == graph.pathBindings.end() ? "" : binding->second;
                std::unordered_set<std::string> aliases;
                while (!net.empty()) {
                    if (graph.driverConflicts.contains(net) || !aliases.insert(net).second)
                        uncertain();
                    const auto writer = graph.pathAssignments.find(net);
                    if (writer == graph.pathAssignments.end())
                        break;
                    if (writer->second.empty() || driven.contains(net))
                        uncertain();
                    net = writer->second;
                }
                const auto it = incoming.find(sink);
                if (it == incoming.end()) {
                    if (!graph.connectedPorts.contains(sink) || graph.tieOffPorts.contains(sink))
                        break;
                    // A top input is a known boundary. Other expressions
                    // without a peer edge cannot prove absence.
                    if (binding == graph.pathBindings.end())
                        uncertain();
                    const auto port = ports.find(net);
                    if (port == ports.end() || port->second->instancePath != graph.topModule ||
                        port->second->direction != ArgumentDirection::In)
                        uncertain();
                    break;
                }
                const auto driver = driven.find(net);
                const bool adjacent = driver != driven.end() && driver->second == rule.from;
                const Connection* edge = nullptr;
                for (const auto* candidate : it->second) {
                    if (adjacent && upstream.contains(candidate->source.fullPath()))
                        continue;
                    if (candidate->kind != ConnectionKind::Direct || candidate->narrowing || candidate->extendedFrom ||
                        !candidate->source.width || candidate->source.width != candidate->dest.width ||
                        (candidate->sourceBits && candidate->sourceBits->width() != candidate->source.width) ||
                        (candidate->destBits && candidate->destBits->width() != candidate->dest.width))
                        uncertain();
                    const auto src = graph.pathBindings.find(candidate->source.fullPath());
                    if (src == graph.pathBindings.end() || binding == graph.pathBindings.end())
                        uncertain();
                    if (src->second != net) {
                        projected.emplace(candidate->source.fullPath(), candidate);
                        continue;
                    }
                    if (edge)
                        uncertain();
                    edge = candidate;
                }
                if (!edge)
                    uncertain();
                // A child output bound to its enclosing output projects a
                // second edge onto the same sink. Both name the same route.
                while (true) {
                    const auto source = edge->source.fullPath();
                    projected.erase(source);
                    if (source == rule.from)
                        match = edge;
                    const auto child = driven.find(source);
                    if (child == driven.end())
                        break;
                    const auto nested = projected.find(child->second);
                    if (nested == projected.end() || nested->second->dest.fullPath() != sink ||
                        graph.pathAssignments.contains(source) || graph.driverConflicts.contains(source))
                        uncertain();
                    edge = nested->second;
                }
                if (match && projected.empty())
                    break;
                // Port dependencies are only a may-read relation. Advance
                // exclusively through a proven whole-input copy.
                const auto& owner = edge->source.instancePath;
                const auto deps = graph.portDependencies.find(owner);
                if (deps == graph.portDependencies.end())
                    uncertain();
                const auto copy = deps->second.copies.find(edge->source.portName);
                if (copy == deps->second.copies.end() || copy->second.inputBits.low != 0 ||
                    copy->second.inputBits.width() != edge->source.width)
                    uncertain();
                sink = owner + "." + copy->second.input;
                const auto input = ports.find(sink);
                if (input == ports.end() || input->second->direction != ArgumentDirection::In ||
                    input->second->width != edge->source.width)
                    uncertain();
            }
            // A second driver through an alias can look like an upstream
            // projection, even when the requested source matches directly.
            if (!projected.empty())
                uncertain();
            if (rule.required == bool(match))
                continue;
            Issue issue;
            issue.type = rule.required ? Issue::Type::EXPECT_MISSING : Issue::Type::EXPECT_FORBIDDEN;
            issue.severity = Issue::Severity::ERROR;
            issue.port = *from;
            issue.sgdcTarget = rule.to;
            if (match && match->dest.fullPath() == rule.to)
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
