#include "LintCollector.h"

#include "CompilationSession.h"

#include <slang/diagnostics/DiagnosticClient.h>
#include <slang/diagnostics/DiagnosticEngine.h>
#include <slang/diagnostics/Diagnostics.h>
#include <slang/driver/Driver.h>
#include <slang/text/SourceManager.h>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <set>
#include <tuple>
#include <unordered_set>

namespace connect {

namespace {

struct LintFinding {
    std::string option;
    std::string message;
    std::string file;
    uint32_t line = 0;
    uint32_t column = 0;
    std::string symbolPath;
};

class LintClient final : public slang::DiagnosticClient {
public:
    std::vector<LintFinding> findings;

    void report(const slang::ReportedDiagnostic& diagnostic) override {
        if (diagnostic.severity != slang::DiagnosticSeverity::Warning || !engine || !sourceManager)
            return;
        LintFinding finding;
        finding.option = std::string(engine->getOptionName(diagnostic.originalDiagnostic.code));
        finding.message = std::string(diagnostic.formattedMessage);
        if (diagnostic.location.valid()) {
            finding.file = getFileName(diagnostic.location);
            finding.line = static_cast<uint32_t>(sourceManager->getLineNumber(diagnostic.location));
            finding.column = static_cast<uint32_t>(sourceManager->getColumnNumber(diagnostic.location));
        }
        if (const auto* symbol = diagnostic.originalDiagnostic.symbol)
            finding.symbolPath = symbol->getHierarchicalPath();
        findings.push_back(std::move(finding));
    }
};

} // namespace

const std::vector<std::string>& slangLintExcludedOptions() {
    // Every slang warning is reported except notes about the tool itself.
    static const std::vector<std::string> options = {"unknown-warning-option", "missing-timescale"};
    return options;
}

std::vector<Issue> collectSlangLintIssues(const std::vector<std::string>& compilationArgs, const std::string& top) {
    auto args = svlens::CompilationSession::expandFilelists(compilationArgs);
    if (args.empty())
        args.emplace_back("svlens");
    args.emplace_back("-Weverything");
    if (!top.empty()) {
        args.emplace_back("--top");
        args.emplace_back(top);
    }
    std::vector<const char*> argv;
    argv.reserve(args.size());
    for (const auto& arg : args)
        argv.push_back(arg.c_str());

    slang::driver::Driver driver;
    driver.addStandardArgs();
    if (!driver.parseCommandLine(static_cast<int>(argv.size()), argv.data()) || !driver.processOptions())
        return {};
    auto client = std::make_shared<LintClient>();
    driver.diagEngine.clearClients();
    driver.diagEngine.addClient(client);
    if (!driver.parseAllSources())
        return {};
    (void)driver.runFullCompilation(/* quiet */ true);

    const std::unordered_set<std::string_view> excluded(slangLintExcludedOptions().begin(),
                                                        slangLintExcludedOptions().end());
    std::vector<Issue> issues;
    std::set<std::tuple<std::string, std::string, uint32_t, uint32_t, std::string>> seen;
    for (const auto& finding : client->findings) {
        if (finding.option.empty() || excluded.contains(finding.option))
            continue;
        if (!seen.emplace(finding.option, finding.file, finding.line, finding.column, finding.message).second)
            continue;
        Issue issue;
        issue.type = Issue::Type::LINT;
        issue.severity = Issue::Severity::WARN;
        issue.ruleId = "slang:" + finding.option;
        const auto dot = finding.symbolPath.rfind('.');
        if (!finding.symbolPath.empty()) {
            issue.port.instancePath = dot == std::string::npos ? std::string{} : finding.symbolPath.substr(0, dot);
            issue.port.portName = dot == std::string::npos ? finding.symbolPath : finding.symbolPath.substr(dot + 1);
        } else {
            issue.port.portName =
                std::filesystem::path(finding.file).filename().string() + ":" + std::to_string(finding.line);
        }
        issue.file = finding.file;
        issue.lineNumber = finding.line;
        issue.columnNumber = finding.column;
        issue.detail = finding.message + " [-W" + finding.option + "]";
        issues.push_back(std::move(issue));
    }
    std::stable_sort(issues.begin(), issues.end(), [](const Issue& a, const Issue& b) {
        return std::tie(a.file, a.lineNumber, a.columnNumber, a.ruleId) <
               std::tie(b.file, b.lineNumber, b.columnNumber, b.ruleId);
    });
    return issues;
}

} // namespace connect
