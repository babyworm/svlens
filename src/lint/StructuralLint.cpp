#include "lint/LintRules.h"

namespace connect {

std::vector<Issue> collectStructuralLintIssues(slang::ast::Compilation& compilation, const std::string& top) {
    (void)compilation;
    (void)top;
    return {};
}

} // namespace connect
