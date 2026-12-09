#include "GraphDiff.h"

#include <map>
#include <stdexcept>

#include <yaml-cpp/yaml.h>

namespace connect {

namespace {

using Key = std::pair<std::string, std::string>;

// Strip width annotations like [31:0] from the port name portion only.
// Preserves generate indices in the path: top.genblk[3].u_bus.o_data[31:0]
// → top.genblk[3].u_bus.o_data
std::string stripWidth(const std::string& s) {
    auto lastDot = s.rfind('.');
    if (lastDot == std::string::npos) {
        // No dot — strip any trailing [...]
        auto pos = s.find('[');
        return (pos != std::string::npos) ? s.substr(0, pos) : s;
    }
    // Only strip [ from the portion after the last dot (port name)
    auto pos = s.find('[', lastDot);
    return (pos != std::string::npos) ? s.substr(0, pos) : s;
}

[[noreturn]] void badBaseline(const std::string& path, const std::string& why) {
    throw std::runtime_error("diff baseline '" + path + "' " + why);
}

std::string scalarOr(const YAML::Node& node, const char* key, const std::string& path, const std::string& what) {
    const auto value = node[key];
    if (!value)
        return {};
    if (!value.IsScalar())
        badBaseline(path, "has a non-scalar '" + std::string(key) + "' in " + what);
    return value.as<std::string>();
}

std::string endpoint(const YAML::Node& node, const char* key, const std::string& path, const std::string& what) {
    const auto value = node[key];
    if (!value)
        return {};
    if (!value.IsMap())
        badBaseline(path, "has a malformed '" + std::string(key) + "' endpoint in " + what);
    const auto instance = scalarOr(value, "instance", path, what);
    const auto port = scalarOr(value, "port", path, what);
    return instance.empty() ? port : instance + "." + port;
}

// Pair baseline and current issues that share `key()`, preferring exact
// detail matches first so duplicates on one port are paired precisely.
void diffIssues(const std::vector<DiffIssue>& baseline, const std::vector<DiffIssue>& current, DiffResult& result) {
    std::vector<bool> baseUsed(baseline.size(), false);
    std::vector<bool> currUsed(current.size(), false);
    std::multimap<std::string, size_t> baseByKey;
    for (size_t i = 0; i < baseline.size(); ++i)
        baseByKey.emplace(baseline[i].key(), i);

    for (bool requireSameDetail : {true, false}) {
        for (size_t c = 0; c < current.size(); ++c) {
            if (currUsed[c])
                continue;
            auto [first, last] = baseByKey.equal_range(current[c].key());
            for (auto it = first; it != last; ++it) {
                const size_t b = it->second;
                if (baseUsed[b] || (requireSameDetail && baseline[b].detail != current[c].detail))
                    continue;
                baseUsed[b] = true;
                currUsed[c] = true;
                break;
            }
        }
    }

    for (size_t c = 0; c < current.size(); ++c)
        if (!currUsed[c])
            result.issuesAdded.push_back(current[c]);
    for (size_t b = 0; b < baseline.size(); ++b)
        if (!baseUsed[b])
            result.issuesResolved.push_back(baseline[b]);
}

} // anonymous namespace

std::string DiffIssue::key() const {
    return type + '|' + ruleId + '|' + port + '|' + source + '|' + dest;
}

DiffResult computeDiff(const DiffInput& baseline, const DiffInput& current) {
    DiffResult result;

    // Index baseline connections by (source, dest) -> status
    std::map<Key, std::string> baseMap;
    for (const auto& c : baseline.connections) {
        baseMap[{c.source, c.dest}] = c.status;
    }

    // Index current connections by (source, dest) -> status
    std::map<Key, std::string> currMap;
    for (const auto& c : current.connections) {
        currMap[{c.source, c.dest}] = c.status;
    }

    // Find added and changed
    for (const auto& c : current.connections) {
        Key key{c.source, c.dest};
        auto it = baseMap.find(key);
        if (it == baseMap.end()) {
            result.added.push_back(c);
        } else if (it->second != c.status) {
            result.changed.push_back({c.source, c.dest, it->second, c.status});
        }
    }

    // Find removed
    for (const auto& c : baseline.connections) {
        Key key{c.source, c.dest};
        if (currMap.find(key) == currMap.end()) {
            result.removed.push_back(c);
        }
    }

    diffIssues(baseline.issues, current.issues, result);
    return result;
}

DiffInput loadDiffInputFromJson(const std::string& jsonPath) {
    // yaml-cpp can parse JSON natively (JSON is a subset of YAML).
    YAML::Node root;
    try {
        root = YAML::LoadFile(jsonPath);
    } catch (const YAML::BadFile&) {
        badBaseline(jsonPath, "cannot be opened");
    } catch (const YAML::Exception& e) {
        badBaseline(jsonPath, std::string("is not valid JSON: ") + e.what());
    }

    if (!root.IsMap() || !root["connections"] || !root["connections"].IsSequence())
        badBaseline(jsonPath, "is not a connect_report.json (no 'connections' array)");

    DiffInput input;
    try {
        for (const auto& conn : root["connections"]) {
            if (!conn.IsMap())
                badBaseline(jsonPath, "has a 'connections' entry that is not an object");
            std::string source = scalarOr(conn, "source", jsonPath, "connections");
            std::string dest = scalarOr(conn, "dest", jsonPath, "connections");
            std::string status = scalarOr(conn, "status", jsonPath, "connections");
            if (status.empty())
                status = "OK";

            if (source.empty() || dest.empty())
                continue;

            input.connections.push_back({stripWidth(source), stripWidth(dest), status});
        }

        if (const auto issues = root["issues"]) {
            if (!issues.IsSequence())
                badBaseline(jsonPath, "has an 'issues' value that is not an array");
            for (const auto& node : issues) {
                if (!node.IsMap())
                    badBaseline(jsonPath, "has an 'issues' entry that is not an object");
                DiffIssue issue;
                issue.type = scalarOr(node, "type", jsonPath, "issues");
                issue.severity = scalarOr(node, "severity", jsonPath, "issues");
                issue.ruleId = scalarOr(node, "rule_id", jsonPath, "issues");
                issue.port = scalarOr(node, "port", jsonPath, "issues");
                issue.detail = scalarOr(node, "detail", jsonPath, "issues");
                issue.file = scalarOr(node, "file", jsonPath, "issues");
                const auto line = scalarOr(node, "line", jsonPath, "issues");
                issue.line = line.empty() ? 0 : static_cast<uint32_t>(std::stoul(line));
                issue.source = endpoint(node, "source", jsonPath, "issues");
                issue.dest = endpoint(node, "dest", jsonPath, "issues");
                if (issue.type.empty())
                    badBaseline(jsonPath, "has an 'issues' entry without a 'type'");
                input.issues.push_back(std::move(issue));
            }
        }
    } catch (const YAML::Exception& e) {
        badBaseline(jsonPath, std::string("could not be read: ") + e.what());
    } catch (const std::logic_error&) {
        badBaseline(jsonPath, "has a non-integer issue 'line'");
    }

    return input;
}

} // namespace connect
