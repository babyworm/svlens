#include "lint/LintRules.h"

namespace connect {

Issue makeLintIssue(const std::string& rule, const std::string& scope, const std::string& name,
                    slang::SourceLocation location, std::string detail) {
    Issue issue;
    issue.type = Issue::Type::LINT;
    issue.severity = Issue::Severity::WARN;
    issue.ruleId = "svlens:" + rule;
    issue.port.instancePath = scope;
    issue.port.portName = name;
    issue.port.location = location;
    issue.detail = std::move(detail);
    return issue;
}

} // namespace connect
