#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include "ConnCli.h"
#include "CdcCli.h"
#include "CommonCli.h"

TEST_CASE("ConnCli parser: parses basic flags and compilation args", "[cli][conn]") {
    const char* argv[] = {
        "sv-conncheck",
        "--version",
        "--help",
        "--top", "soc_top",
        "-o", "outdir",
        "rtl/top.sv"
    };

    std::vector<std::string> compilationArgs;
    auto opts = connect::parseConnArgs(8, argv, compilationArgs);

    CHECK(opts.showVersion);
    CHECK(opts.showHelp);
    CHECK(opts.topModule == "soc_top");
    CHECK(opts.outputDir == "outdir");
    REQUIRE(compilationArgs.size() == 4);
    CHECK(compilationArgs[1] == "--top");
    CHECK(compilationArgs[2] == "soc_top");
    CHECK(compilationArgs[3] == "rtl/top.sv");
}

TEST_CASE("CdcCli parser: parses basic flags and mode-specific options", "[cli][cdc]") {
    const char* argv[] = {
        "sv-cdccheck",
        "--version",
        "--help",
        "--clock-yaml", "clocks.yaml",
        "--sync-stages", "3",
        "-o", "cdc_out",
        "rtl/top.sv"
    };

    std::vector<std::string> compilationArgs;
    auto opts = cdccli::parseCdcArgs(10, argv, compilationArgs);

    CHECK(opts.showVersion);
    CHECK(opts.showHelp);
    CHECK(opts.clockYamlFile == "clocks.yaml");
    CHECK(opts.syncStages == 3);
    CHECK(opts.outputDir == "cdc_out");
    REQUIRE(compilationArgs.size() == 2);
    CHECK(compilationArgs[1] == "rtl/top.sv");
}

TEST_CASE("CdcCli parser: invalid sync-stages is captured as parse error", "[cli][cdc]") {
    const char* argv[] = {
        "sv-cdccheck",
        "--sync-stages", "abc",
        "rtl/top.sv"
    };

    std::vector<std::string> compilationArgs;
    auto opts = cdccli::parseCdcArgs(4, argv, compilationArgs);

    CHECK(opts.syncStages == 2);
    CHECK(opts.parseError == "--sync-stages requires an integer value");
}

TEST_CASE("CommonCli both-mode routing keeps common args and splits prefixed mode args", "[cli][common]") {
    char arg0[] = "svlens";
    char arg1[] = "both";
    char arg2[] = "--top";
    char arg3[] = "soc_top";
    char arg4[] = "-o";
    char arg5[] = "reports";
    char arg6[] = "--conn-format";
    char arg7[] = "json";
    char arg8[] = "--cdc-sync-stages";
    char arg9[] = "3";
    char arg10[] = "rtl/top.sv";
    char* argv[] = {arg0, arg1, arg2, arg3, arg4, arg5, arg6, arg7, arg8, arg9, arg10};

    const std::unordered_set<std::string> connValueOptions = {
        "--output", "-o", "--format", "--waiver", "--expect", "--diff",
        "--trace", "--convention", "--depth", "--top"
    };
    const std::unordered_set<std::string> cdcValueOptions = {
        "--output", "-o", "--format", "--sdc", "--clock-yaml", "--waiver",
        "--dump-graph", "--sync-stages", "--top", "-f", "-F"
    };

    auto dispatch = commoncli::routeBothModeArgs(11, argv, 2, connValueOptions, cdcValueOptions);

    CHECK(dispatch.explicitOutput);
    CHECK(dispatch.outputBase == "reports");
    CHECK(dispatch.connArgs[0] == "sv-conncheck");
    CHECK(dispatch.cdcArgs[0] == "sv-cdccheck");
    CHECK(dispatch.connArgs[1] == "--top");
    CHECK(dispatch.connArgs[2] == "soc_top");
    CHECK(dispatch.cdcArgs[1] == "--top");
    CHECK(dispatch.cdcArgs[2] == "soc_top");
    CHECK(dispatch.connArgs[3] == "--format");
    CHECK(dispatch.connArgs[4] == "json");
    CHECK(dispatch.cdcArgs[3] == "--sync-stages");
    CHECK(dispatch.cdcArgs[4] == "3");
    CHECK(dispatch.connArgs.back() == "rtl/top.sv");
    CHECK(dispatch.cdcArgs.back() == "rtl/top.sv");
}

// --- conn usage review (conn-01, conn-03, conn-07, gap-08): strict conn option parsing.
namespace {
connect::ConnCliOptions parseConn(std::vector<const char*> args, std::vector<std::string>* compilationArgs = nullptr) {
    args.insert(args.begin(), "svlens");
    std::vector<std::string> scratch;
    return connect::parseConnArgs(static_cast<int>(args.size()), args.data(),
                                  compilationArgs ? *compilationArgs : scratch);
}
} // namespace

TEST_CASE("ConnCli parser: missing and invalid values are parse errors", "[cli][conn][conn-01]") {
    CHECK(parseConn({"--top", "t", "--format"}).parseError == "--format requires a value");
    CHECK(parseConn({"--top", "t", "-o"}).parseError == "-o/--output requires a value");
    // The next option is not taken as the value.
    auto swallowed = parseConn({"--top", "t", "--waiver", "--format", "json"});
    CHECK(swallowed.parseError == "--waiver requires a value");
    CHECK(swallowed.waiverFile.empty());
    CHECK(swallowed.format == "json");
    auto shortOption = parseConn({"--top", "t", "--format", "-o", "out"});
    CHECK(shortOption.parseError == "--format requires a value");
    CHECK(shortOption.outputDir == "out");

    CHECK(parseConn({"--top", "t", "--depth", "abc"}).parseError == "--depth requires an integer >= -1, got 'abc'");
    CHECK(parseConn({"--top", "t", "--depth", "2x"}).parseError == "--depth requires an integer >= -1, got '2x'");
    CHECK(parseConn({"--top", "t", "--depth", "-2"}).parseError == "--depth requires an integer >= -1, got '-2'");
    auto unlimited = parseConn({"--top", "t", "--depth", "-1"});
    CHECK(unlimited.parseError.empty());
    CHECK(unlimited.depth == -1);
    CHECK(parseConn({"--top", "t", "--depth", "0"}).depth == 0);
}

TEST_CASE("ConnCli parser: repeated single-value options are parse errors", "[cli][conn][conn-01]") {
    for (const char* flag : {"--top", "--format", "--diff", "--expect", "--waiver", "--convention", "--user-rules",
                             "--fail-on", "--trace", "--depth"}) {
        const std::string value = std::string(flag) == "--depth" ? "1" : "x";
        auto opts = parseConn({"--top", "t", flag, value.c_str(), flag, value.c_str()});
        // The hint covers `svlens all`, which passes conn both --format and --conn-format.
        const std::string name(flag);
        CHECK(opts.parseError == name + " given more than once (in 'svlens all', use either " + name + " or --conn-" +
                                     name.substr(2) + ", not both)");
    }
    CHECK(parseConn({"--top", "t", "-o", "a", "--output", "b"}).parseError == "-o/--output given more than once");
}

// Review follow-up (conn-01): `--expect "$SPEC"` with SPEC unset used to run
// as if --expect were absent, so the connectivity gate failed open.
TEST_CASE("ConnCli parser: an empty option value is a missing value", "[cli][conn][conn-01]") {
    for (const char* flag : {"--format", "--diff", "--expect", "--waiver", "--convention", "--user-rules", "--fail-on",
                             "--trace", "--depth", "-o", "--output"}) {
        std::vector<std::string> compilationArgs;
        auto opts = parseConn({"--top", "t", flag, "", "a.sv"}, &compilationArgs);
        const std::string name = std::string(flag) == "-o" || std::string(flag) == "--output" ? "-o/--output" : flag;
        CHECK(opts.parseError == name + " requires a value (got an empty string)");
        CHECK_FALSE(connect::validateConnOptions(opts));
        // The empty string is consumed, not handed to slang as a file name.
        CHECK(std::find(compilationArgs.begin(), compilationArgs.end(), "") == compilationArgs.end());
    }
    CHECK(parseConn({"--top", ""}).parseError == "--top requires a value (got an empty string)");
}

TEST_CASE("ConnCli parser: new gating options and slang pass-through", "[cli][conn][conn-03][conn-07][gap-08]") {
    std::vector<std::string> compilationArgs;
    auto opts = parseConn({"--top", "t", "-q", "--fail-on", "error", "--fail-on-diff", "--diff", "base.json", "-I",
                           "inc", "+define+X=1", "--std", "1800-2017", "-f", "list.f", "a.sv"},
                          &compilationArgs);
    CHECK(opts.parseError.empty());
    CHECK(opts.quiet);
    CHECK(opts.failOn == "error");
    CHECK(opts.failOnDiff);
    CHECK(opts.diffFile == "base.json");
    // slang reports its own command-line errors under this name.
    REQUIRE(compilationArgs.size() == 11);
    CHECK(compilationArgs[0] == "svlens conn");
    CHECK(compilationArgs[3] == "-I");
    CHECK(compilationArgs[10] == "a.sv");

    CHECK(parseConn({"--top", "t"}).failOn == "info");
    // --help still works on a command line that has errors.
    auto help = parseConn({"--depth", "abc", "--help"});
    CHECK(help.showHelp);
    CHECK_FALSE(help.parseError.empty());
}

TEST_CASE("ConnCli validation: usage errors are rejected before compiling", "[cli][conn][conn-01]") {
    CHECK_FALSE(connect::validateConnOptions(parseConn({"--top", "t", "--depth", "abc"})));
    CHECK_FALSE(connect::validateConnOptions(parseConn({"a.sv"})));
    CHECK_FALSE(connect::validateConnOptions(parseConn({"--top", "t", "--format", "xml"})));
    CHECK_FALSE(connect::validateConnOptions(parseConn({"--top", "t", "--fail-on", "warning"})));
    CHECK_FALSE(connect::validateConnOptions(parseConn({"--top", "t", "--fail-on-diff"})));
    CHECK(connect::validateConnOptions(parseConn({"--top", "t", "--format", "table", "--fail-on", "none"})));
}
