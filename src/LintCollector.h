#pragma once

#include "Issue.h"

#include <string>
#include <vector>

namespace connect {

// Re-runs slang over the same compilation arguments with -Weverything and
// semantic/dataflow analysis enabled, and converts each warning
// into a LINT issue (`rule_id` = "slang:<warning-option>"). The separate run
// keeps analysis (which freezes its compilation) away from svlens' own passes.
std::vector<Issue> collectSlangLintIssues(const std::vector<std::string>& compilationArgs, const std::string& top);

// slang warning options that are not reported (tool or environment notes).
const std::vector<std::string>& slangLintExcludedOptions();

} // namespace connect
