#pragma once

#include "Issue.h"

#include <slang/ast/Compilation.h>

#include <string>
#include <vector>

namespace connect {

// Structural RTL lint that slang's own warnings do not cover, reported as
// LINT issues with `rule_id` = "svlens:<rule>":
//   comb-loop            combinational feedback, confirmed at bit level
//   blocking-in-ff       blocking `=` to a non-local variable in a clocked block
//   nonblocking-in-comb  nonblocking `<=` in a combinational block
//   case-incomplete      case without default whose constant items do not cover the selector
//   multi-driven         a bit driven by more than one process, assign, or output port
std::vector<Issue> collectRtlLintIssues(slang::ast::Compilation& compilation, const std::string& top);

} // namespace connect
