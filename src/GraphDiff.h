#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace connect {

struct DiffConnection {
    std::string source;
    std::string dest;
    std::string status;
};

// One connect_report.json `issues[*]` entry, reduced to the fields that
// identify it across runs. `source`/`dest` are "instance.port" paths.
struct DiffIssue {
    std::string type;
    std::string severity;
    std::string ruleId;
    std::string port;
    std::string source;
    std::string dest;
    std::string detail;
    std::string file;
    uint32_t line = 0;

    // Identity across runs for port-anchored findings: type + rule id +
    // port path + endpoints. `detail` is deliberately excluded so a
    // reworded message or a changed width on the same finding does not
    // read as resolved-plus-new.
    std::string key() const;

    // True for findings anchored to source text rather than to a port:
    // `file` is set and `port` is "<file>:<line>" (or the file itself).
    // That locator moves when lines are inserted above the finding and
    // when svlens runs from another directory, so computeDiff pairs these
    // findings by type, rule id, file (matching path tail) and message
    // without the locator echo, nearest line first -- never by `key()`.
    bool fileAnchored() const;
};

struct DiffInput {
    std::vector<DiffConnection> connections;
    std::vector<DiffIssue> issues;
};

struct ChangedConnection {
    std::string source;
    std::string dest;
    std::string oldStatus;
    std::string newStatus;
};

struct DiffResult {
    std::vector<DiffConnection> added;
    std::vector<DiffConnection> removed;
    std::vector<ChangedConnection> changed;
    std::vector<DiffIssue> issuesAdded;    // active now, absent from the baseline
    std::vector<DiffIssue> issuesResolved; // in the baseline, no longer active
    bool empty() const {
        return added.empty() && removed.empty() && changed.empty() && issuesAdded.empty() &&
               issuesResolved.empty();
    }
    // Changes that count as findings under --fail-on-diff: every added,
    // removed, or changed connection plus every newly appearing issue.
    // Resolved issues are improvements and never count.
    size_t regressionCount() const { return added.size() + removed.size() + changed.size() + issuesAdded.size(); }
};

DiffResult computeDiff(const DiffInput& baseline, const DiffInput& current);

// Load a baseline connect_report.json. Throws std::runtime_error naming
// the file when it is missing, unreadable, not JSON/YAML, or not a
// connect_report (no `connections` array, or a malformed `issues` list).
DiffInput loadDiffInputFromJson(const std::string& jsonPath);

} // namespace connect
