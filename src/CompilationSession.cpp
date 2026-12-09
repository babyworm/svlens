#include "CompilationSession.h"

#include "sv-cdccheck/filelist_parser.h"

#include <slang/ast/symbols/CompilationUnitSymbols.h>
#include <slang/diagnostics/Diagnostics.h>

#include <algorithm>
#include <cstdio>
#include <stdexcept>

namespace svlens {

namespace {

struct FilelistExpansion {
    std::vector<std::string> args;
    std::vector<std::string> hints;
    std::string error;
    bool forwardedFilelistOptions = false;
};

std::vector<std::string> languageVersions(const std::vector<std::string>& args) {
    std::vector<std::string> versions;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--std" && i + 1 < args.size())
            versions.push_back(args[++i]);
        else if (args[i].starts_with("--std="))
            versions.push_back(args[i].substr(6));
    }
    return versions;
}

void appendFilelist(sv_cdccheck::FilelistResult& fl, std::vector<std::string>& languages,
                    std::vector<std::string>& out) {
    for (auto& arg : fl.extra_args)
        out.push_back(std::move(arg));
    // slang rejects a repeated --std even with the same value, which would make
    // two filelists that both say "--std 1800-2017" unusable together.
    if (!fl.language_version.empty() &&
        std::find(languages.begin(), languages.end(), fl.language_version) == languages.end()) {
        languages.push_back(fl.language_version);
        out.push_back("--std");
        out.push_back(std::move(fl.language_version));
    }
    for (auto& src : fl.source_files)
        out.push_back(std::move(src));
    for (auto& inc : fl.include_dirs) {
        out.push_back("-I");
        out.push_back(std::move(inc));
    }
    for (auto& def : fl.defines) {
        out.push_back("-D");
        out.push_back(std::move(def));
    }
    for (auto& dir : fl.library_dirs) {
        out.push_back("-y");
        out.push_back(std::move(dir));
    }
    for (auto& lib : fl.library_files) {
        out.push_back("-v");
        out.push_back(std::move(lib));
    }
    if (!fl.lib_extensions.empty()) {
        std::string libext = "+libext";
        for (const auto& ext : fl.lib_extensions)
            libext += "+" + ext;
        out.push_back(std::move(libext));
    }
}

// Top-level -f/-F arguments are relative to the current directory; everything
// inside a filelist is relative to that filelist (FilelistParser). This differs
// on purpose from slang's own -f, which is current-directory relative.
FilelistExpansion expandFilelists(const std::vector<std::string>& args) {
    FilelistExpansion expansion;
    if (args.empty())
        return expansion;

    auto languages = languageVersions(args);
    expansion.args.push_back(args.front());
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if ((arg == "-f" || arg == "-F") && i + 1 < args.size()) {
            auto fl = sv_cdccheck::FilelistParser::parse(args[++i]);
            for (auto& hint : fl.hints)
                expansion.hints.push_back(std::move(hint));
            if (!fl.ok()) {
                expansion.error = std::move(fl.error);
                return expansion;
            }
            expansion.forwardedFilelistOptions |= !fl.extra_args.empty();
            appendFilelist(fl, languages, expansion.args);
            continue;
        }

        expansion.args.push_back(arg);
    }

    return expansion;
}

// slang prefixes command-line errors with the program name ("<name>: <msg>").
// Naming the mode, plus ": error", makes them read like every other svlens
// error ("svlens conn: error: unknown command line argument '-sverilog'").
std::string slangProgramName(std::string_view argv0) {
    std::string name(argv0);
    if (name == "sv-conncheck")
        name = "svlens conn";
    else if (name == "sv-cdccheck")
        name = "svlens cdc";
    else if (name == "svlens-metrics")
        name = "svlens metrics";
    else if (!name.starts_with("svlens"))
        name = "svlens";
    return name + ": error";
}

} // namespace

bool CompilationSession::fail(std::string_view message, std::string* errorMessage) {
    if (errorMessage)
        *errorMessage = std::string(message);
    return false;
}

void CompilationSession::emit(std::string text) {
    if (text.empty())
        return;
    if (text.back() != '\n')
        text += '\n';
    std::fputs(text.c_str(), stderr);
    std::fflush(stderr);
    diagnostics_ += text;
}

bool CompilationSession::compile(const std::vector<std::string>& args,
                                 std::string* errorMessage) {
    driver_ = std::make_unique<slang::driver::Driver>();
    compilation_.reset();
    expandedArgs_.clear();
    sourceFiles_.clear();
    hints_.clear();
    diagnostics_.clear();
    driver_->addStandardArgs();

    // Hints only matter when the run fails; print them after the detailed
    // errors and before the caller's one-line summary.
    auto failWithHints = [&](std::string message) {
        std::string hints;
        for (const auto& hint : hints_)
            hints += "hint: " + hint + "\n";
        emit(std::move(hints));
        return fail(message, errorMessage);
    };

    auto expansion = expandFilelists(args);
    hints_ = std::move(expansion.hints);
    if (!expansion.error.empty())
        return failWithHints(expansion.error);
    expandedArgs_ = std::move(expansion.args);

    const std::string programName =
        slangProgramName(expandedArgs_.empty() ? std::string_view("svlens") : expandedArgs_.front());
    std::vector<const char*> argv;
    argv.reserve(expandedArgs_.size() + 1);
    argv.push_back(programName.c_str());
    for (size_t i = 1; i < expandedArgs_.size(); ++i)
        argv.push_back(expandedArgs_[i].c_str());

    if (!driver_->parseCommandLine(static_cast<int>(argv.size()), argv.data())) {
        if (expansion.forwardedFilelistOptions) {
            hints_.push_back(
                "filelist options that svlens does not handle itself are passed to slang "
                "unchanged; to skip a simulator-only option, put --cmd-ignore "
                "<option>,<number of values> before -f (for example --cmd-ignore -sverilog,0)");
        }
        return failWithHints("invalid compiler option (slang's error is shown above)");
    }

    if (!driver_->processOptions())
        return failWithHints(
            "could not load the input files or apply the compiler options (see the errors above)");

    for (const auto& path : driver_->sourceLoader.getFilePaths())
        sourceFiles_.push_back(path.string());

    if (!driver_->parseAllSources())
        return failWithHints("could not load or parse the source files (see the errors above)");

    compilation_ = driver_->createCompilation();
    if (!compilation_)
        return failWithHints("slang could not create a compilation from the inputs");

    compilation_->getRoot();
    size_t errors = 0;
    for (const auto& diagnostic : compilation_->getAllDiagnostics()) {
        if (diagnostic.isError())
            ++errors;
    }
    if (errors) {
        compilation_.reset();
        return failWithHints("elaboration reported " + std::to_string(errors) + " error(s)");
    }

    if (errorMessage)
        errorMessage->clear();
    return true;
}

slang::ast::Compilation& CompilationSession::compilation() {
    if (!compilation_)
        throw std::logic_error("CompilationSession::compilation called before compile()");
    return *compilation_;
}

const slang::ast::Compilation& CompilationSession::compilation() const {
    if (!compilation_)
        throw std::logic_error("CompilationSession::compilation called before compile()");
    return *compilation_;
}

const slang::ast::InstanceSymbol* CompilationSession::findTopInstance(
    std::string_view topName) const {
    if (!compilation_)
        return nullptr;

    const auto& root = compilation_->getRoot();
    for (auto* inst : root.topInstances) {
        if (inst && inst->name == topName)
            return inst;
    }
    return nullptr;
}

} // namespace svlens
