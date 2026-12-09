#include <catch2/catch_test_macros.hpp>
#include <cstdlib>
#include <fstream>
#include <filesystem>
#include <system_error>
#include <unistd.h>
#include "sv-cdccheck/filelist_parser.h"

namespace fs = std::filesystem;
using namespace sv_cdccheck;

// Helper: write a temp file and return its path
static fs::path writeTempFile(const std::string& content, const std::string& suffix = ".f") {
    static int counter = 0;
    auto path = fs::temp_directory_path() /
                ("test_filelist_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + suffix);
    std::ofstream(path) << content;
    return path;
}

TEST_CASE("Filelist parser: basic source files", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "rtl/top.sv\n"
        "rtl/core.sv\n",
        base);

    REQUIRE(result.source_files.size() == 2);
    CHECK(result.source_files[0] == (base / "rtl/top.sv").lexically_normal().string());
    CHECK(result.source_files[1] == (base / "rtl/core.sv").lexically_normal().string());
}

TEST_CASE("Filelist parser: +incdir+ single path", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "+incdir+rtl/include\n",
        base);

    REQUIRE(result.include_dirs.size() == 1);
    CHECK(result.include_dirs[0] == (base / "rtl/include").lexically_normal().string());
}

TEST_CASE("Filelist parser: +incdir+ multiple paths", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "+incdir+rtl/include+rtl/common\n",
        base);

    REQUIRE(result.include_dirs.size() == 2);
    CHECK(result.include_dirs[0] == (base / "rtl/include").lexically_normal().string());
    CHECK(result.include_dirs[1] == (base / "rtl/common").lexically_normal().string());
}

TEST_CASE("Filelist parser: +define+ without value", "[filelist]") {
    auto result = FilelistParser::parseString(
        "+define+SYNTHESIS\n");

    REQUIRE(result.defines.size() == 1);
    CHECK(result.defines[0] == "SYNTHESIS");
}

TEST_CASE("Filelist parser: +define+ with value", "[filelist]") {
    auto result = FilelistParser::parseString(
        "+define+DATA_WIDTH=32\n");

    REQUIRE(result.defines.size() == 1);
    CHECK(result.defines[0] == "DATA_WIDTH=32");
}

TEST_CASE("Filelist parser: comments and blank lines ignored", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "// This is a comment\n"
        "# This is also a comment\n"
        "\n"
        "   \n"
        "rtl/top.sv\n"
        "// Another comment\n",
        base);

    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == (base / "rtl/top.sv").lexically_normal().string());
}

TEST_CASE("Filelist parser: inline comments stripped", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "rtl/top.sv // main top module\n",
        base);

    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == (base / "rtl/top.sv").lexically_normal().string());
}

TEST_CASE("Filelist parser: -y library directory", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "-y lib/\n",
        base);

    REQUIRE(result.library_dirs.size() == 1);
    CHECK(result.library_dirs[0] == (base / "lib/").lexically_normal().string());
}

TEST_CASE("Filelist parser: -v library file", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "-v lib/cells.v\n",
        base);

    REQUIRE(result.library_files.size() == 1);
    CHECK(result.library_files[0] == (base / "lib/cells.v").lexically_normal().string());
}

TEST_CASE("Filelist parser: +libext+ parsing", "[filelist]") {
    auto result = FilelistParser::parseString(
        "+libext+.v+.sv\n");

    REQUIRE(result.lib_extensions.size() == 2);
    CHECK(result.lib_extensions[0] == ".v");
    CHECK(result.lib_extensions[1] == ".sv");
}

TEST_CASE("Filelist parser: nested -f resolves relative to the containing filelist", "[filelist]") {
    // Regression: nested -f used to resolve its target and entries from the
    // current directory, unlike top-level -f and nested -F.
    auto root = fs::temp_directory_path() / ("filelist_nested_f_" + std::to_string(::getpid()));
    fs::remove_all(root);
    fs::create_directories(root / "rtl" / "sub");
    std::ofstream(root / "rtl" / "sub" / "sub.f") << "cpu.sv\n";
    std::ofstream(root / "rtl" / "outer.f") << "-f sub/sub.f\nouter_file.sv\n";

    auto result = FilelistParser::parse(root / "rtl" / "outer.f");
    fs::remove_all(root);

    REQUIRE(result.ok());
    REQUIRE(result.source_files.size() == 2);
    CHECK(result.source_files[0] == (root / "rtl" / "sub" / "cpu.sv").lexically_normal().string());
    CHECK(result.source_files[1] == (root / "rtl" / "outer_file.sv").lexically_normal().string());
}

TEST_CASE("Filelist parser: -F relative to filelist location", "[filelist]") {
    // Create a subdirectory for inner filelist
    auto sub_dir = fs::temp_directory_path() / "filelist_test_sub";
    fs::create_directories(sub_dir);

    auto inner = sub_dir / "inner.f";
    std::ofstream(inner) << "sub_module.sv\n";

    // Outer filelist uses -F with path relative to outer's location
    auto outer = fs::temp_directory_path() / "filelist_test_outer.f";
    std::ofstream(outer) << "-F filelist_test_sub/inner.f\n";

    auto result = FilelistParser::parse(outer);
    fs::remove(inner);
    fs::remove(outer);
    fs::remove(sub_dir);

    // sub_module.sv should be resolved relative to inner.f's directory
    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == (sub_dir / "sub_module.sv").lexically_normal().string());
}

TEST_CASE("Filelist parser: non-existent filelist is an error naming it", "[filelist]") {
    auto result = FilelistParser::parse("/nonexistent/path/to/file.f");

    CHECK_FALSE(result.ok());
    CHECK(result.error.find("cannot open filelist '/nonexistent/path/to/file.f'") != std::string::npos);
    CHECK(result.source_files.empty());
    CHECK(result.include_dirs.empty());
    CHECK(result.defines.empty());
}

TEST_CASE("Filelist parser: circular nesting is an error", "[filelist]") {
    // A filelist that references itself must stop with an error instead of
    // silently truncating at the nesting limit.
    auto path = fs::temp_directory_path() / ("filelist_circular_" + std::to_string(::getpid()) + ".f");
    std::ofstream(path) << "-f " + path.filename().string() + "\nsome_file.sv\n";

    auto result = FilelistParser::parse(path);
    fs::remove(path);

    CHECK_FALSE(result.ok());
    CHECK(result.error.find("circular") != std::string::npos);
    CHECK(result.error.find(":1") != std::string::npos);
}

TEST_CASE("Filelist parser: mixed content", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "// Project filelist\n"
        "rtl/top.sv\n"
        "rtl/core.sv\n"
        "\n"
        "+incdir+rtl/include\n"
        "+define+SYNTHESIS\n"
        "+define+DATA_WIDTH=32\n"
        "-y lib/\n"
        "-v lib/cells.v\n"
        "+libext+.v+.sv\n",
        base);

    CHECK(result.source_files.size() == 2);
    CHECK(result.include_dirs.size() == 1);
    CHECK(result.defines.size() == 2);
    CHECK(result.library_dirs.size() == 1);
    CHECK(result.library_files.size() == 1);
    CHECK(result.lib_extensions.size() == 2);
}

TEST_CASE("Filelist parser: parse from file", "[filelist]") {
    auto path = writeTempFile(
        "rtl/top.sv\n"
        "+incdir+rtl/include\n"
        "+define+SYNTHESIS\n");

    auto result = FilelistParser::parse(path);
    auto base = fs::absolute(path).parent_path();
    fs::remove(path);

    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == (base / "rtl/top.sv").lexically_normal().string());
    REQUIRE(result.include_dirs.size() == 1);
    CHECK(result.include_dirs[0] == (base / "rtl/include").lexically_normal().string());
    REQUIRE(result.defines.size() == 1);
    CHECK(result.defines[0] == "SYNTHESIS");
}

// ---------------------------------------------------------------------------
// Directive grammar (usage review: root-01, inp-01, inp-08, inp-07, gap-07)
// ---------------------------------------------------------------------------

namespace {

std::string under(const fs::path& base, const std::string& rel) {
    return (base / rel).lexically_normal().string();
}

/// Creates a fresh scratch directory and removes it at scope exit.
struct ScratchDir {
    fs::path path;
    explicit ScratchDir(const std::string& name) :
        path(fs::temp_directory_path() / (name + "_" + std::to_string(::getpid()))) {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~ScratchDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

/// Switches the current directory, restoring it at scope exit.
struct CwdGuard {
    fs::path saved = fs::current_path();
    explicit CwdGuard(const fs::path& dir) { fs::current_path(dir); }
    ~CwdGuard() { fs::current_path(saved); }
};

} // namespace

TEST_CASE("Filelist parser: -I and -D lines, spaced and joined", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "-I rtl/include\n"
        "-Iinc2\n"
        "--include-directory=inc3\n"
        "-D SYNTHESIS\n"
        "-DWIDTH=8\n",
        base);

    REQUIRE(result.ok());
    CHECK(result.source_files.empty());
    REQUIRE(result.include_dirs.size() == 3);
    CHECK(result.include_dirs[0] == under(base, "rtl/include"));
    CHECK(result.include_dirs[1] == under(base, "inc2"));
    CHECK(result.include_dirs[2] == under(base, "inc3"));
    REQUIRE(result.defines.size() == 2);
    CHECK(result.defines[0] == "SYNTHESIS");
    CHECK(result.defines[1] == "WIDTH=8");
}

TEST_CASE("Filelist parser: --std with a space or =", "[filelist]") {
    auto spaced = FilelistParser::parseString("--std 1800-2017\n");
    REQUIRE(spaced.ok());
    CHECK(spaced.language_version == "1800-2017");
    CHECK(spaced.source_files.empty());

    auto joined = FilelistParser::parseString("--std=1800-2023\n");
    REQUIRE(joined.ok());
    CHECK(joined.language_version == "1800-2023");
}

TEST_CASE("Filelist parser: +define+ splits every + separated macro", "[filelist]") {
    auto result = FilelistParser::parseString("+define+FOO+BAR=2\n");
    REQUIRE(result.defines.size() == 2);
    CHECK(result.defines[0] == "FOO");
    CHECK(result.defines[1] == "BAR=2");
}

TEST_CASE("Filelist parser: several tokens per line and inline comments", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "+incdir+include +define+SYNTHESIS\n"
        "pkg/soc_pkg.sv top/soc_top.sv\n"
        "sub/cpu.sv   # trailing hash comment\n"
        "sub/bus.sv // trailing slash comment\n"
        "/* block\n comment */ sub/uart.sv\n"
        "+define+TAG=a#b\n",
        base);

    REQUIRE(result.ok());
    REQUIRE(result.source_files.size() == 5);
    CHECK(result.source_files[0] == under(base, "pkg/soc_pkg.sv"));
    CHECK(result.source_files[1] == under(base, "top/soc_top.sv"));
    CHECK(result.source_files[2] == under(base, "sub/cpu.sv"));
    CHECK(result.source_files[3] == under(base, "sub/bus.sv"));
    CHECK(result.source_files[4] == under(base, "sub/uart.sv"));
    REQUIRE(result.include_dirs.size() == 1);
    REQUIRE(result.defines.size() == 2);
    CHECK(result.defines[0] == "SYNTHESIS");
    CHECK(result.defines[1] == "TAG=a#b");
}

TEST_CASE("Filelist parser: double quotes keep spaces in one token", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "\"dir with space/top.sv\" +define+MSG=\\\"hi\\\"\n", base);

    REQUIRE(result.ok());
    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == under(base, "dir with space/top.sv"));
    REQUIRE(result.defines.size() == 1);
    CHECK(result.defines[0] == "MSG=\"hi\"");

    auto open = FilelistParser::parseString("\"unterminated.sv\n");
    CHECK_FALSE(open.ok());
    CHECK(open.error.find("unterminated double quote in <filelist>:1") != std::string::npos);
}

TEST_CASE("Filelist parser: other options pass through instead of becoming sources", "[filelist]") {
    auto base = fs::temp_directory_path();
    auto result = FilelistParser::parseString(
        "-sverilog +lint=all\n"
        "--timescale 1ns/1ps\n"
        "--isystem sys/inc\n"
        "--libmap=maps/lib.map\n"
        "-Wno-unused\n"
        "top.sv\n",
        base);

    REQUIRE(result.ok());
    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == under(base, "top.sv"));
    const std::vector<std::string> expected = {
        "-sverilog", "+lint=all", "--timescale", "1ns/1ps", "--isystem", under(base, "sys/inc"),
        "--libmap=" + under(base, "maps/lib.map"), "-Wno-unused"};
    CHECK(result.extra_args == expected);
}

TEST_CASE("Filelist parser: option without a value is an error", "[filelist]") {
    auto result = FilelistParser::parseString("top.sv\n-I\n");
    CHECK_FALSE(result.ok());
    CHECK(result.error == "option '-I' in <filelist>:2 is missing its value");
}

TEST_CASE("Filelist parser: environment variables expand in every form", "[filelist]") {
    ::setenv("SVLENS_FL_ROOT", "/proj/rtl", 1);
    auto result = FilelistParser::parseString(
        "+incdir+$SVLENS_FL_ROOT/include\n"
        "$SVLENS_FL_ROOT/pkg.sv\n"
        "${SVLENS_FL_ROOT}/top.sv\n"
        "$(SVLENS_FL_ROOT)/cpu.sv\n"
        "-D PRICE=\\$5\n",
        fs::temp_directory_path());
    ::unsetenv("SVLENS_FL_ROOT");

    REQUIRE(result.ok());
    REQUIRE(result.include_dirs.size() == 1);
    CHECK(result.include_dirs[0] == "/proj/rtl/include");
    REQUIRE(result.source_files.size() == 3);
    CHECK(result.source_files[0] == "/proj/rtl/pkg.sv");
    CHECK(result.source_files[1] == "/proj/rtl/top.sv");
    CHECK(result.source_files[2] == "/proj/rtl/cpu.sv");
    REQUIRE(result.defines.size() == 1);
    CHECK(result.defines[0] == "PRICE=$5");
}

TEST_CASE("Filelist parser: undefined environment variable names variable and line", "[filelist]") {
    ::unsetenv("SVLENS_FL_UNDEFINED");
    auto result = FilelistParser::parseString(
        "top.sv\n"
        "// $SVLENS_FL_UNDEFINED in a comment is ignored\n"
        "${SVLENS_FL_UNDEFINED}/cpu.sv\n");

    CHECK_FALSE(result.ok());
    CHECK(result.error ==
          "undefined environment variable 'SVLENS_FL_UNDEFINED' in <filelist>:3");
}

TEST_CASE("Filelist parser: UTF-8 BOM and CRLF line endings", "[filelist]") {
    ScratchDir dir("filelist_bom");
    auto path = dir.path / "bom.f";
    std::ofstream(path, std::ios::binary) << "\xEF\xBB\xBF+incdir+.\r\nintegration.sv\r\n+define+A\r\n";

    auto result = FilelistParser::parse(path);
    REQUIRE(result.ok());
    REQUIRE(result.include_dirs.size() == 1);
    CHECK(result.include_dirs[0] == under(dir.path, "."));
    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == under(dir.path, "integration.sv"));
    REQUIRE(result.defines.size() == 1);
    CHECK(result.defines[0] == "A");
}

// ---------------------------------------------------------------------------
// Path rule and errors (usage review: inp-04, inp-05, root-14)
// ---------------------------------------------------------------------------

TEST_CASE("Filelist parser: nested -f and -F resolve the same way from any directory", "[filelist]") {
    ScratchDir dir("filelist_nested_cwd");
    fs::create_directories(dir.path / "rtl" / "sub" / "deeper");
    std::ofstream(dir.path / "rtl" / "sub" / "deeper" / "leaf.f") << "leaf.sv\n-I inc\n";
    std::ofstream(dir.path / "rtl" / "sub" / "sub.f") << "cpu.sv\n-F deeper/leaf.f\n";
    std::ofstream(dir.path / "rtl" / "top_f.f") << "-f sub/sub.f\ntop.sv\n";
    std::ofstream(dir.path / "rtl" / "top_F.f") << "-F sub/sub.f\ntop.sv\n";

    const std::vector<std::string> expectedSources = {
        under(dir.path, "rtl/sub/cpu.sv"), under(dir.path, "rtl/sub/deeper/leaf.sv"),
        under(dir.path, "rtl/top.sv")};
    const std::vector<std::string> expectedIncludes = {under(dir.path, "rtl/sub/deeper/inc")};

    for (const auto& cwd : {dir.path, dir.path / "rtl", fs::path("/")}) {
        CwdGuard guard(cwd);
        for (const char* name : {"top_f.f", "top_F.f"}) {
            auto result = FilelistParser::parse(dir.path / "rtl" / name);
            INFO("cwd=" << cwd << " filelist=" << name);
            REQUIRE(result.ok());
            CHECK(result.source_files == expectedSources);
            CHECK(result.include_dirs == expectedIncludes);
        }
    }
}

TEST_CASE("Filelist parser: missing nested filelist names it and its parent line", "[filelist]") {
    ScratchDir dir("filelist_missing_nested");
    std::ofstream(dir.path / "top.f") << "top.sv\n\n-F does_not_exist.f\n";

    auto result = FilelistParser::parse(dir.path / "top.f");
    CHECK_FALSE(result.ok());
    CHECK(result.error.find("cannot open filelist") != std::string::npos);
    CHECK(result.error.find("does_not_exist.f") != std::string::npos);
    CHECK(result.error.find((dir.path / "top.f").string() + ":3") != std::string::npos);
}

TEST_CASE("Filelist parser: nesting deeper than the limit is an error", "[filelist]") {
    ScratchDir dir("filelist_deep");
    const int levels = FilelistParser::MAX_RECURSION + 2;
    for (int i = 0; i < levels; ++i)
        std::ofstream(dir.path / ("l" + std::to_string(i) + ".f")) << "-f l" << (i + 1) << ".f\n";
    std::ofstream(dir.path / ("l" + std::to_string(levels) + ".f")) << "leaf.sv\n";

    auto result = FilelistParser::parse(dir.path / "l0.f");
    CHECK_FALSE(result.ok());
    CHECK(result.error.find("nesting is deeper than") != std::string::npos);
}

TEST_CASE("Filelist parser: hint when a path only exists relative to the current directory",
          "[filelist]") {
    // README-style layout: rtl/filelist.f lists rtl/... paths, which svlens
    // resolves to rtl/rtl/...; the hint explains the rule.
    ScratchDir dir("filelist_cwd_hint");
    fs::create_directories(dir.path / "rtl" / "top");
    std::ofstream(dir.path / "rtl" / "top" / "soc_top.sv") << "module soc_top; endmodule\n";
    std::ofstream(dir.path / "rtl" / "filelist.f") << "rtl/top/soc_top.sv\n";

    CwdGuard guard(dir.path);
    auto result = FilelistParser::parse("rtl/filelist.f");
    REQUIRE(result.ok());
    REQUIRE(result.source_files.size() == 1);
    CHECK(result.source_files[0] == under(dir.path, "rtl/rtl/top/soc_top.sv"));
    REQUIRE(result.hints.size() == 1);
    CHECK(result.hints[0].find("'rtl/top/soc_top.sv' (rtl/filelist.f:1)") != std::string::npos);
    CHECK(result.hints[0].find("relative to the current directory") != std::string::npos);
}
