#include <catch2/catch_test_macros.hpp>

#include "CdcCli.h"
#include "CommonCli.h"
#include "ConnCli.h"
#include "MetricsCli.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

using Args = std::vector<std::string>;

const std::vector<commoncli::AnalysisMode>& realModes() {
    static const std::vector<commoncli::AnalysisMode> modes = {
        {"conn", commoncli::makeModeParser(&connect::parseConnArgs, "svlens conn")},
        {"cdc", commoncli::makeModeParser(&cdccli::parseCdcArgs, "svlens cdc")},
        {"metrics", commoncli::makeModeParser(&metrics::parseMetricsArgs, "svlens metrics")},
    };
    return modes;
}

const commoncli::AnalysisMode& mode(const std::string& name) {
    for (const auto& m : realModes())
        if (m.name == name)
            return m;
    FAIL("no mode " << name);
    return realModes().front();
}

commoncli::AllModeArgs route(const Args& args) {
    return commoncli::routeAllModeArgs(args, realModes());
}

const Args& connArgs(const commoncli::AllModeArgs& r) { return r.modeArgs[0]; }
const Args& cdcArgs(const commoncli::AllModeArgs& r) { return r.modeArgs[1]; }
const Args& metricsArgs(const commoncli::AllModeArgs& r) { return r.modeArgs[2]; }

bool hasPair(const Args& args, const std::string& option, const std::string& value) {
    for (size_t i = 0; i + 1 < args.size(); ++i)
        if (args[i] == option && args[i + 1] == value)
            return true;
    return false;
}

bool has(const Args& args, const std::string& arg) {
    return std::find(args.begin(), args.end(), arg) != args.end();
}

} // namespace

TEST_CASE("CommonCli: probeOption asks the mode's own parser", "[cli][common][root-07]") {
    const auto cdc = commoncli::probeOption(mode("cdc").parse, "--sync-cell");
    CHECK(cdc.known);
    CHECK(cdc.takesValue);
    CHECK(cdc.repeatable);

    const auto sva = commoncli::probeOption(mode("cdc").parse, "--emit-sva");
    CHECK(sva.known);
    CHECK(sva.takesValue);
    CHECK_FALSE(sva.repeatable);

    const auto strict = commoncli::probeOption(mode("cdc").parse, "--strict");
    CHECK(strict.known);
    CHECK_FALSE(strict.takesValue);

    CHECK(commoncli::probeOption(mode("conn").parse, "--fail-on").takesValue);
    CHECK(commoncli::probeOption(mode("metrics").parse, "--roots").takesValue);
    CHECK(commoncli::probeOption(mode("metrics").parse, "--top").takesValue);
    CHECK(commoncli::probeOption(mode("metrics").parse, "--no-normalize-bit-lanes").known);
    CHECK_FALSE(commoncli::probeOption(mode("metrics").parse, "--no-normalize-bit-lanes").takesValue);

    // slang options are not mode options.
    CHECK_FALSE(commoncli::probeOption(mode("conn").parse, "--std").known);
    CHECK_FALSE(commoncli::probeOption(mode("cdc").parse, "-f").known);
    CHECK_FALSE(commoncli::probeOption(mode("metrics").parse, "-I").known);
}

TEST_CASE("CommonCli all: every cdc value option keeps its value out of the sources", "[cli][common][root-07][all-04]") {
    const auto r = route({"--top", "t", "rtl/top.sv", "--cdc-sync-cell", "my_sync", "--cdc-glitch-free-mux-cell",
                          "gfmux", "--cdc-emit-sva", "out.sva", "--cdc-config", "cells.yaml", "--cdc-sync-cell", "s2"});
    REQUIRE(r.error.empty());
    CHECK(r.passThrough == Args{"rtl/top.sv"});
    CHECK(hasPair(cdcArgs(r), "--sync-cell", "my_sync"));
    CHECK(hasPair(cdcArgs(r), "--sync-cell", "s2"));
    CHECK(hasPair(cdcArgs(r), "--glitch-free-mux-cell", "gfmux"));
    CHECK(hasPair(cdcArgs(r), "--emit-sva", "out.sva"));
    CHECK(hasPair(cdcArgs(r), "--cdc-config", "cells.yaml"));
    CHECK_FALSE(has(connArgs(r), "my_sync"));

    // The double-prefixed spelling still reaches --cdc-config.
    const auto alias = route({"--top", "t", "a.sv", "--cdc-cdc-config", "cells.yaml"});
    REQUIRE(alias.error.empty());
    CHECK(hasPair(cdcArgs(alias), "--cdc-config", "cells.yaml"));
    CHECK(alias.passThrough == Args{"a.sv"});
}

TEST_CASE("CommonCli all: every metrics option is forwarded with its value", "[cli][common][root-08][all-08][metrics-15]") {
    const auto r = route({"--top", "t", "a.sv", "--metrics-roots", "outputs", "--metrics-max-depth", "3",
                          "--metrics-lane-min-width", "4", "--metrics-no-normalize-bit-lanes", "--metrics-topk", "abc"});
    REQUIRE(r.error.empty());
    CHECK(r.passThrough == Args{"a.sv"});
    CHECK(hasPair(metricsArgs(r), "--roots", "outputs"));
    CHECK(hasPair(metricsArgs(r), "--max-depth", "3"));
    CHECK(hasPair(metricsArgs(r), "--lane-min-width", "4"));
    CHECK(has(metricsArgs(r), "--no-normalize-bit-lanes"));
    // The value check stays with the metrics parser.
    CHECK(hasPair(metricsArgs(r), "--topk", "abc"));

    const auto conn = route({"--top", "t", "a.sv", "--conn-fail-on", "error"});
    REQUIRE(conn.error.empty());
    CHECK(hasPair(connArgs(conn), "--fail-on", "error"));
    CHECK(conn.passThrough == Args{"a.sv"});
}

TEST_CASE("CommonCli all: unknown and malformed prefixed options are errors", "[cli][common][root-08][all-05]") {
    CHECK(route({"--top", "t", "a.sv", "--cdc-stric"}).error ==
          "unknown option '--cdc-stric' (svlens cdc has no option '--stric'; see 'svlens help cdc')");
    CHECK(route({"--top", "t", "a.sv", "--metrics-bogus"}).error.find("unknown option '--metrics-bogus'") == 0);
    CHECK(route({"--top", "t", "a.sv", "--metrics-emit-cone"}).error.find("unknown option") == 0);
    CHECK(route({"--top", "t", "a.sv", "--conn-bogus"}).error.find("unknown option '--conn-bogus'") == 0);
    CHECK(route({"--top", "t", "a.sv", "--metrics-topk"}).error == "--metrics-topk requires a value");
    CHECK(route({"--top", "t", "--cdc-format", "--conn-format", "json", "a.sv"}).error ==
          "--cdc-format requires a value");
    CHECK(route({"--top", "t", "a.sv", "--cdc-strict=1"}).error == "--cdc-strict does not take a value");
    CHECK(route({"--top", "t", "a.sv", "--conn-format", "json", "--conn-format", "md"}).error ==
          "--conn-format given more than once");
    CHECK(route({"--top", "t", "a.sv", "--conn-output", "x"}).error.find("set the root with -o") != std::string::npos);
    CHECK(route({"--top", "t", "a.sv", "--cdc-top", "x"}).error.find("give --top once") != std::string::npos);
}

TEST_CASE("CommonCli all: unprefixed analysis options name the prefixed form", "[cli][common][all-07]") {
    CHECK(route({"--top", "t", "a.sv", "--sdc", "c.sdc"}).error ==
          "'--sdc' is a cdc option; in 'svlens all' write it as --cdc-sdc");
    CHECK(route({"--top", "t", "a.sv", "--topk", "1"}).error ==
          "'--topk' is a metrics option; in 'svlens all' write it as --metrics-topk");
    CHECK(route({"--top", "t", "a.sv", "--format", "json"}).error ==
          "'--format' is an option of conn, cdc and metrics; in 'svlens all' give it per analysis: "
          "--conn-format, --cdc-format or --metrics-format");
    CHECK(route({"--top", "t", "a.sv", "--waiver", "w.yaml"}).error.find("--conn-waiver or --cdc-waiver") !=
          std::string::npos);
    CHECK(route({"--top", "t", "a.sv", "--strict"}).error.find("--cdc-strict") != std::string::npos);
}

TEST_CASE("CommonCli all: --opt=value works for common and prefixed options", "[cli][common][all-05][gap-09]") {
    const auto r = route({"--top=t", "--output=out", "a.sv", "--cdc-format=json", "--metrics-topk=1",
                          "--std=1800-2017", "--conn-format=md"});
    REQUIRE(r.error.empty());
    CHECK(r.top == "t");
    CHECK(r.outputRoot == "out");
    CHECK(r.explicitOutput);
    CHECK(hasPair(cdcArgs(r), "--format", "json"));
    CHECK(hasPair(metricsArgs(r), "--topk", "1"));
    CHECK(hasPair(connArgs(r), "--format", "md"));
    // slang's own --opt=value form reaches the compile unchanged.
    CHECK(r.passThrough == Args{"a.sv", "--std=1800-2017"});
}

TEST_CASE("CommonCli all: common options, defaults and pass-through", "[cli][common][all-01][inp-12]") {
    const auto r = route({"-q", "-f", "rtl/files.f", "--top", "soc", "-I", "inc", "+define+X=1", "--timescale",
                          "1ns/1ps", "top.sv", "--cmd-ignore", "-sverilog,0"});
    REQUIRE(r.error.empty());
    CHECK(r.outputRoot == "./svlens_reports");
    CHECK_FALSE(r.explicitOutput);
    CHECK(r.passThrough ==
          Args{"-f", "rtl/files.f", "-I", "inc", "+define+X=1", "--timescale", "1ns/1ps", "top.sv", "--cmd-ignore",
               "-sverilog,0"});
    for (const auto& args : r.modeArgs) {
        CHECK(hasPair(args, "--top", "soc"));
        CHECK(has(args, "-q"));
    }

    CHECK(route({"--top", "a", "--top", "b", "x.sv"}).error == "--top given more than once");
    // AM-R4: the repeat is named as typed, in the wording every mode uses.
    CHECK(route({"--top", "a", "-o", "r1", "--output", "r2", "x.sv"}).error == "--output given more than once");
    CHECK(route({"--top", "a", "-o", "r1", "-o", "r2", "x.sv"}).error == "-o given more than once");
    CHECK(route({"--top", "-o", "r", "x.sv"}).error == "--top requires a value");
    CHECK(route({"--top=", "x.sv"}).error == "--top requires a non-empty value");
    CHECK(route({"--top", "a", "-o", "", "x.sv"}).error == "-o requires a non-empty value");
    CHECK(route({"--top", "a", "--output=", "x.sv"}).error == "--output requires a non-empty value");

    // --help wins over an earlier error, as in every mode.
    const auto help = route({"--cdc-bogus", "--help"});
    CHECK(help.showHelp);
}

TEST_CASE("CommonCli all: --<mode>-help is a help request that wins over other problems", "[cli][common][all-help]") {
    // It used to reach the mode parser only, so a missing --top or an
    // earlier bad option was reported instead of the help.
    for (const char* option : {"--conn-help", "--cdc-help", "--metrics-help"}) {
        CAPTURE(option);
        CHECK(route({"a.sv", option}).showHelp);
        CHECK(route({"--cdc-bogus", "a.sv", option}).showHelp);
        CHECK(route({"--top", option}).showHelp);
    }
    const auto version = route({"--top", "t", "a.sv", "--metrics-version"});
    CHECK(version.showVersion);
    CHECK(version.error.empty());
    CHECK(route({"--top", "t", "a.sv", "--conn-help=1"}).showHelp);
}

TEST_CASE("CommonCli: one wording for repeated options and output directories", "[cli][common][AM-R4]") {
    CHECK(commoncli::duplicateOptionError("--cdc-format") == "--cdc-format given more than once");
    CHECK(commoncli::outputDirectoryError("out", "Not a directory") ==
          "cannot create output directory (-o) 'out': Not a directory");

    // pid-suffixed: concurrent ctest runs on one host must not share it.
    const auto dir =
        std::filesystem::temp_directory_path() / ("svlens_common_cli_outdir_" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "file") << "x";
    const auto notADirectory = [](const std::string& path) {
        return "cannot create output directory (-o) '" + path + "': Not a directory";
    };
    CHECK(commoncli::outputDirectoryConflict((dir / "missing").string()).empty());
    CHECK(commoncli::outputDirectoryConflict((dir / "missing" / "sub").string()).empty());
    CHECK(commoncli::outputDirectoryConflict(dir.string()).empty());
    CHECK(commoncli::outputDirectoryConflict(dir.string() + "/").empty());
    CHECK(commoncli::outputDirectoryConflict((dir / "file").string()) == notADirectory((dir / "file").string()));
    CHECK(commoncli::createOutputDirectory((dir / "a" / "b").string()).empty());
    CHECK(std::filesystem::is_directory(dir / "a" / "b"));
    CHECK(commoncli::createOutputDirectory((dir / "file" / "sub").string()) ==
          notADirectory((dir / "file" / "sub").string()));

    // CC-R3: a parent that is a file, or a file named with a trailing slash,
    // is a conflict found with the options, with one reason in both helpers
    // (create_directories alone says "File exists" for "file/").
    for (const auto& path : {(dir / "file" / "sub").string(), (dir / "file" / "sub" / "deeper").string(),
                             (dir / "file").string() + "/"}) {
        CAPTURE(path);
        CHECK(commoncli::outputDirectoryConflict(path) == notADirectory(path));
        CHECK(commoncli::createOutputDirectory(path) == notADirectory(path));
    }
    CHECK(std::filesystem::is_regular_file(dir / "file"));
    std::filesystem::remove_all(dir);
}

TEST_CASE("CommonCli: every mode's parser and the all router word an option error the same way",
          "[cli][common][wording]") {
    CHECK(commoncli::missingValueError("--cdc-sdc") == "--cdc-sdc requires a value");
    CHECK(commoncli::emptyValueError("-o") == "-o requires a non-empty value");
    CHECK(commoncli::looksLikeOption("-o"));
    CHECK(commoncli::looksLikeOption("--top"));
    CHECK_FALSE(commoncli::looksLikeOption("-"));
    CHECK_FALSE(commoncli::looksLikeOption("-1"));
    CHECK_FALSE(commoncli::looksLikeOption("out"));

    struct Case {
        Args args;
        std::string error; // the same in every mode
    };
    const std::vector<Case> cases = {
        {{"--top", "t", "-o", "a", "-o", "b"}, "-o given more than once"},
        {{"--top", "t", "--output", "a", "--output", "b"}, "--output given more than once"},
        {{"--top", "t", "-o", "a", "--output", "b"}, "--output given more than once"},
        {{"--top", "t", "--top", "u"}, "--top given more than once"},
        {{"--top", "t", "-o"}, "-o requires a value"},
        {{"--top", "-o", "a"}, "--top requires a value"},
        {{"--top", ""}, "--top requires a non-empty value"},
        {{"--top", "t", "-o", ""}, "-o requires a non-empty value"},
        {{"--top", "t", "--output", ""}, "--output requires a non-empty value"},
    };
    for (const auto& c : cases) {
        for (const auto& m : realModes()) {
            CAPTURE(m.name, c.args);
            CHECK(m.parse(c.args).error == c.error);
        }
        CAPTURE(c.args);
        CHECK(route(c.args).error == c.error);
    }
    // A value that starts with '-' and a digit is a value in every mode.
    for (const auto& m : realModes()) {
        CAPTURE(m.name);
        CHECK(m.parse({"--top", "t", "-o", "-1"}).error.empty());
    }
}

TEST_CASE("CommonCli: splitInlineValues splits only the mode's value options", "[cli][common][gap-09]") {
    CHECK(commoncli::splitInlineValues({"--top=x", "--format=json", "--std=1800-2017", "a.sv"}, mode("conn").parse) ==
          Args{"--top", "x", "--format", "json", "--std=1800-2017", "a.sv"});
    CHECK(commoncli::splitInlineValues({"--output=o", "--topk=2", "--emit-cones=1"}, mode("metrics").parse) ==
          Args{"--output", "o", "--topk", "2", "--emit-cones=1"});
    CHECK(commoncli::splitInlineValues({"--top=", "a.sv"}, mode("cdc").parse) == Args{"--top", "", "a.sv"});
}

TEST_CASE("CommonCli: one wording for unknown options and input files that cannot be read",
          "[cli][common][wording]") {
    CHECK(commoncli::unknownOptionError("--bogus", "cdc") == "unknown option '--bogus' (see 'svlens help cdc')");
    CHECK(commoncli::unknownOptionError("--bogus", "all") == "unknown option '--bogus' (see 'svlens help all')");
    CHECK(commoncli::unknownOptionError("--bogus", "") == "unknown option '--bogus' (see 'svlens --help')");
    CHECK(commoncli::cannotOpenError("-f", "x.f", "") == "-f 'x.f': cannot open file");
    CHECK(commoncli::cannotOpenError("-f", "x.f", "Is a directory") == "-f 'x.f': cannot open file: Is a directory");

    namespace fs = std::filesystem;
    // pid-suffixed: concurrent ctest runs on one host must not share it.
    const auto dir = fs::temp_directory_path() / ("svlens_common_cli_inputs_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir / "adir");
    std::ofstream(dir / "file") << "x";
    fs::create_symlink("loop_b", dir / "loop_a");
    fs::create_symlink("loop_a", dir / "loop_b");
    auto path = [&](const char* name) { return (dir / name).string(); };

    CHECK(commoncli::inputFileError("--waiver", path("file")).empty());
    CHECK_FALSE(commoncli::cannotOpenReason(path("file")));
    // Missing, also under a missing directory or a file: no reason to add.
    for (const auto& missing : {path("missing.yaml"), path("nodir") + "/w.yaml", path("file") + "/w.yaml"}) {
        CAPTURE(missing);
        CHECK(commoncli::inputFileError("--waiver", missing) == "--waiver '" + missing + "': cannot open file");
    }
    // It exists but cannot be read: the OS reason.
    CHECK(commoncli::inputFileError("--sdc", path("adir")) == "--sdc '" + path("adir") + "': cannot open file: Is a directory");
    CHECK(commoncli::inputFileError("--sdc", path("loop_a")) ==
          "--sdc '" + path("loop_a") + "': cannot open file: Too many levels of symbolic links");
    if (::geteuid() != 0) { // root reads a mode-000 file
        std::ofstream(dir / "locked") << "x";
        fs::permissions(dir / "locked", fs::perms::none);
        CHECK(commoncli::inputFileError("--baseline", path("locked")) ==
              "--baseline '" + path("locked") + "': cannot open file: Permission denied");
        fs::permissions(dir / "locked", fs::perms::owner_all);
    }
    // A pipe ("--baseline <(git show ...)") is checked without being read.
    int fds[2];
    REQUIRE(::pipe(fds) == 0);
    REQUIRE(::write(fds[1], "x", 1) == 1);
    CHECK(commoncli::inputFileError("--baseline", "/dev/fd/" + std::to_string(fds[0])).empty());
    char c = 0;
    CHECK(::read(fds[0], &c, 1) == 1);
    CHECK(c == 'x');
    ::close(fds[0]);
    ::close(fds[1]);
    fs::remove_all(dir);
}

TEST_CASE("CommonCli: an output directory that cannot be created is found with the options",
          "[cli][common][wording]") {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("svlens_common_cli_outdir_create_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    // A dangling symlink is "missing" to status(), but mkdir fails on it.
    fs::create_symlink("nowhere", dir / "dangling");
    for (const auto& out : {(dir / "dangling").string(), (dir / "dangling" / "sub").string()}) {
        CAPTURE(out);
        const std::string error = "cannot create output directory (-o) '" + out + "': File exists";
        CHECK(commoncli::outputDirectoryConflict(out) == error);
        CHECK(commoncli::createOutputDirectory(out) == error);
    }
    // A parent we cannot add entries to (root can).
    if (::geteuid() != 0) {
        fs::create_directories(dir / "ro");
        fs::permissions(dir / "ro", fs::perms::owner_read | fs::perms::owner_exec);
        for (const auto& out : {(dir / "ro" / "sub").string(), (dir / "ro" / "sub" / "deeper").string()}) {
            CAPTURE(out);
            const std::string error = "cannot create output directory (-o) '" + out + "': Permission denied";
            CHECK(commoncli::outputDirectoryConflict(out) == error);
            CHECK(commoncli::createOutputDirectory(out) == error);
        }
        CHECK(commoncli::outputDirectoryConflict((dir / "ro").string()).empty()); // it exists
        fs::permissions(dir / "ro", fs::perms::owner_all);
        CHECK(fs::is_empty(dir / "ro"));
    }
    fs::remove_all(dir);
}

TEST_CASE("CommonCli: mode messages are reworded for svlens all", "[cli][common][root-06][all-02]") {
    CHECK(commoncli::toAllModeMessage(
              "svlens cdc: error: invalid --format 'bogus' (expected md, json, html, sdc, waiver, or all)\n",
              mode("cdc")) ==
          "svlens all: error: invalid --cdc-format 'bogus' (expected md, json, html, sdc, waiver, or all)\n");
    CHECK(commoncli::toAllModeMessage("svlens metrics: error: --fail-on-regression requires --baseline "
                                      "<metrics_report.json>\n",
                                      mode("metrics")) ==
          "svlens all: error: --metrics-fail-on-regression requires --metrics-baseline <metrics_report.json>\n");
    // Shared options, other modes' options, cdc's own --cdc-config and
    // option-like text inside paths keep their spelling.
    CHECK(commoncli::toAllModeMessage("svlens conn: error: -o/--output 'r/conn' exists; --top x\n", mode("conn")) ==
          "svlens all: error: -o/--output 'r/conn' exists; --top x\n");
    CHECK(commoncli::toAllModeMessage("svlens conn: error: --expect '/x': cannot open file\n", mode("conn")) ==
          "svlens all: error: --conn-expect '/x': cannot open file\n");
    CHECK(commoncli::toAllModeMessage("svlens cdc: error: pass it as --conn-waiver, not --waiver\n", mode("cdc")) ==
          "svlens all: error: pass it as --conn-waiver, not --cdc-waiver\n");
    CHECK(commoncli::toAllModeMessage("svlens cdc: error: --cdc-config 'a--sdc': bad\n", mode("cdc")) ==
          "svlens all: error: --cdc-config 'a--sdc': bad\n");
    CHECK(commoncli::toAllModeMessage("svlens cdc: warning: x.sdc:3: ignored\nsvlens cdc: error: --sdc 'x'\n",
                                      mode("cdc")) ==
          "svlens all: warning: x.sdc:3: ignored\nsvlens all: error: --cdc-sdc 'x'\n");
}

TEST_CASE("CommonCli: one usage line per mode, and docs an installed binary can reach", "[cli][common][root-15][root-18]") {
    CHECK(commoncli::usageLine("conn") == "svlens conn [OPTIONS] --top <module> {-f <filelist> | <SV_FILES...>}");
    CHECK(commoncli::usageLine("all") ==
          "svlens all [OPTIONS] [--conn-* ...] [--cdc-* ...] [--metrics-* ...] --top <module> {-f <filelist> | "
          "<SV_FILES...>}");
    const auto docs = commoncli::docsHint();
    CHECK(docs.find("share/doc/svlens") != std::string::npos);
    CHECK(docs.find("https://github.com/babyworm/svlens/tree/main/docs") != std::string::npos);
}
