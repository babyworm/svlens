#pragma once

// Rule families contributing LINT issues to `svlens conn --check-lint`.
// Each function returns issues with `rule_id` = "svlens:<rule>".

#include "Issue.h"

#include <slang/ast/Compilation.h>
#include <slang/text/SourceLocation.h>

#include <string>
#include <vector>

namespace connect {

// Builds one LINT issue located at `location` inside the analyzed compilation.
Issue makeLintIssue(const std::string& rule, const std::string& scope, const std::string& name,
                    slang::SourceLocation location, std::string detail);

// Procedural semantics: sensitivity lists, delays, latches, reassignment,
// case labels, loops, initial blocks, FSM state reachability.
std::vector<Issue> collectProceduralLintIssues(slang::ast::Compilation& compilation, const std::string& top);

// Structure: partial drives/reads, port usage and ordering, implicit nets,
// tri-states, functions, hierarchy, naming.
std::vector<Issue> collectStructuralLintIssues(slang::ast::Compilation& compilation, const std::string& top);

// Expressions: widths, shifts, indices, literals, constant comparisons.
std::vector<Issue> collectExpressionLintIssues(slang::ast::Compilation& compilation, const std::string& top);

// Clock and reset structure (no SDC): reset synchronization, polarity,
// sync/async mixing, reset-domain crossings, clocks used as data and back.
std::vector<Issue> collectResetClockLintIssues(slang::ast::Compilation& compilation, const std::string& top);

// Syntax-level style rules from svlint/Verible that indicate defect risk.
std::vector<Issue> collectStyleLintIssues(slang::ast::Compilation& compilation, const std::string& top);

} // namespace connect
