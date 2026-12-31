#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include "sv-cdccheck/sdc_parser.h"

#include <filesystem>
#include <unistd.h>
#include <fstream>

namespace fs = std::filesystem;
using namespace sv_cdccheck;

static fs::path writeTempSdc(const std::string& content) {
    static int counter = 0;
    auto path = fs::temp_directory_path() /
                ("svlens_sdc_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".sdc");
    std::ofstream(path) << content;
    return path;
}

TEST_CASE("CDC SdcParser: parses create_clock entries", "[cdc][sdc]") {
    auto path = writeTempSdc(
        "create_clock -name sys_clk -period 10 [get_ports sys_clk]\n"
        "create_clock -name axi_clk -period 8 [get_ports axi_clk]\n");

    auto sdc = SdcParser::parse(path);
    fs::remove(path);

    REQUIRE(sdc.clocks.size() == 2);
    CHECK(sdc.clocks[0].name == "sys_clk");
    CHECK(sdc.clocks[0].period.value() == 10.0);
    CHECK(sdc.clocks[1].name == "axi_clk");
}

TEST_CASE("CDC SdcParser: parses generated clocks and clock groups", "[cdc][sdc]") {
    auto path = writeTempSdc(
        "create_clock -name sys_clk -period 10 [get_ports sys_clk]\n"
        "create_generated_clock -name div2_clk -source [get_ports sys_clk] -divide_by 2 [get_pins u_div/clk_out]\n"
        "set_clock_groups -asynchronous -group {sys_clk div2_clk} -group {ext_clk}\n");

    auto sdc = SdcParser::parse(path);
    fs::remove(path);

    REQUIRE(sdc.generated_clocks.size() == 1);
    CHECK(sdc.generated_clocks[0].name == "div2_clk");
    CHECK(sdc.generated_clocks[0].source_clock == "sys_clk");
    REQUIRE(sdc.clock_groups.size() == 1);
    CHECK(sdc.clock_groups[0].type == SdcClockGroup::Type::Asynchronous);
}

TEST_CASE("CDC SdcParser: unsupported generated waveforms cannot become unit copies", "[cdc][sdc][gate]") {
    for (const std::string option :
         {"-phase 90", "-phase_shift 2", "-offset 1", "-waveform {1 6}", "-edges {1 3 5}", "-edge_shift {1 1 1}"}) {
        CAPTURE(option);
        auto path =
            writeTempSdc("create_generated_clock -name G -source [get_ports clk] " + option + " [get_pins u/clk_o]\n");
        auto sdc = SdcParser::parse(path);
        fs::remove(path);
        REQUIRE(sdc.generated_clocks.size() == 1);
        CHECK(sdc.generated_clocks.front().divide_by == 0);
        CHECK_FALSE(sdc.warnings.empty());
    }
}

TEST_CASE("SDC: set_false_path parsing", "[cdc][sdc]") {
    auto tmp = std::filesystem::temp_directory_path() / "test_false_path.sdc";
    {
        std::ofstream ofs(tmp);
        ofs << "create_clock -name clkA -period 10 [get_ports clkA]\n"
            << "create_clock -name clkB -period 20 [get_ports clkB]\n"
            << "set_false_path -from [get_clocks clkA] -to [get_clocks clkB]\n"
            << "set_max_delay 5.0 -from [get_clocks clkA] -to [get_clocks clkB]\n";
    }
    auto constraints = sv_cdccheck::SdcParser::parse(tmp);
    std::filesystem::remove(tmp);

    REQUIRE(constraints.clocks.size() == 2);
    REQUIRE(constraints.false_paths.size() == 1);
    CHECK(constraints.false_paths[0].from == "clkA");
    CHECK(constraints.false_paths[0].to == "clkB");
    CHECK(constraints.false_paths[0].clock_to_clock);

    REQUIRE(constraints.max_delays.size() == 1);
    CHECK(constraints.max_delays[0].delay == Catch::Approx(5.0));
    CHECK(constraints.max_delays[0].from == "clkA");
    CHECK(constraints.max_delays[0].to == "clkB");
    CHECK_FALSE(constraints.max_delays[0].datapath_only);
}

TEST_CASE("SDC: singleton brace selectors retain clock names", "[cdc][sdc]") {
    auto tmp = fs::temp_directory_path() / "test_false_path_braced_clocks.sdc";
    {
        std::ofstream ofs(tmp);
        ofs << "create_clock -name clkA -period 10 [get_ports {clk_a}]\n"
            << "set_false_path -from [get_clocks {clkA}] -to [get_clocks {clkB}]\n";
    }
    auto constraints = SdcParser::parse(tmp);
    fs::remove(tmp);

    REQUIRE(constraints.clocks.size() == 1);
    CHECK(constraints.clocks[0].target == "clk_a");
    REQUIRE(constraints.false_paths.size() == 1);
    CHECK(constraints.false_paths[0].from == "clkA");
    CHECK(constraints.false_paths[0].to == "clkB");
    CHECK(constraints.false_paths[0].clock_to_clock);
}

TEST_CASE("SDC: set_false_path with missing -to", "[cdc][sdc]") {
    auto tmp = fs::temp_directory_path() / "test_false_path_missing_to.sdc";
    {
        std::ofstream ofs(tmp);
        ofs << "set_false_path -from [get_clocks clkA]\n";
    }
    auto constraints = SdcParser::parse(tmp);
    fs::remove(tmp);

    REQUIRE(constraints.false_paths.size() == 1);
    CHECK(constraints.false_paths[0].from == "clkA");
    CHECK(constraints.false_paths[0].to.empty());
}

TEST_CASE("SDC: set_false_path with missing -from", "[cdc][sdc]") {
    auto tmp = fs::temp_directory_path() / "test_false_path_missing_from.sdc";
    {
        std::ofstream ofs(tmp);
        ofs << "set_false_path -to [get_clocks clkB]\n";
    }
    auto constraints = SdcParser::parse(tmp);
    fs::remove(tmp);

    REQUIRE(constraints.false_paths.size() == 1);
    CHECK(constraints.false_paths[0].from.empty());
    CHECK(constraints.false_paths[0].to == "clkB");
}

TEST_CASE("SDC: set_max_delay with malformed value", "[cdc][sdc]") {
    auto tmp = fs::temp_directory_path() / "test_max_delay_malformed.sdc";
    {
        std::ofstream ofs(tmp);
        ofs << "set_max_delay abc -from [get_clocks clkA] -to [get_clocks clkB]\n";
    }
    auto constraints = SdcParser::parse(tmp);
    fs::remove(tmp);

    CHECK(constraints.max_delays.empty());
    CHECK(constraints.skipped_max_delays == 1);
}

TEST_CASE("SDC: set_max_delay with no value", "[cdc][sdc]") {
    auto tmp = fs::temp_directory_path() / "test_max_delay_no_value.sdc";
    {
        std::ofstream ofs(tmp);
        ofs << "set_max_delay -from [get_clocks clkA] -to [get_clocks clkB]\n";
    }
    auto constraints = SdcParser::parse(tmp);
    fs::remove(tmp);

    CHECK(constraints.max_delays.empty());
    CHECK(constraints.skipped_max_delays == 1);
}

TEST_CASE("SDC: max-delay parser keeps one positive clock-pair declaration", "[cdc][sdc][max_delay]") {
    auto tmp = fs::temp_directory_path() / "test_max_delay_datapath_only.sdc";
    {
        std::ofstream ofs(tmp);
        ofs << "set_max_delay 6.5 -datapath_only -from [get_clocks {clkA}] -to [get_clocks clkB]\n";
    }
    auto constraints = SdcParser::parse(tmp);
    fs::remove(tmp);
    REQUIRE(constraints.max_delays.size() == 1);
    CHECK(constraints.max_delays[0].delay == Catch::Approx(6.5));
    CHECK(constraints.max_delays[0].from == "clkA");
    CHECK(constraints.max_delays[0].to == "clkB");
    CHECK(constraints.max_delays[0].datapath_only);
    CHECK(constraints.skipped_max_delays == 0);
}

TEST_CASE("SDC: max-delay parser rejects non-clock or ambiguous declarations", "[cdc][sdc][max_delay]") {
    auto tmp = fs::temp_directory_path() / "test_max_delay_unsupported.sdc";
    {
        std::ofstream ofs(tmp);
        ofs << "set_max_delay 5 -from [get_pins clkA] -to [get_clocks clkB]\n"
            << "set_max_delay 5 -from [get_clocks clkA] -through [get_pins u_mid/D] -to [get_clocks clkB]\n"
            << "set_max_delay 0 -from [get_clocks clkA] -to [get_clocks clkB]\n"
            << "set_max_delay 5ns -from [get_clocks clkA] -to [get_clocks clkB]\n";
    }
    auto constraints = SdcParser::parse(tmp);
    fs::remove(tmp);
    CHECK(constraints.max_delays.empty());
    CHECK(constraints.skipped_max_delays == 4);
}

TEST_CASE("SDC: multicycle parser keeps setup/hold clock-pair declarations", "[cdc][sdc][multicycle]") {
    auto tmp = fs::temp_directory_path() / "test_multicycle_pair.sdc";
    {
        std::ofstream ofs(tmp);
        ofs << "set_multicycle_path 2 -setup -from [get_clocks {clkA}] -to [get_clocks clkB]\n"
            << "set_multicycle_path 1 -hold -from [get_clocks clkA] -to [get_clocks clkB]\n"
            << "set_multicycle_path 3 -start -from [get_clocks clkB] -to [get_clocks clkA]\n";
    }
    auto constraints = SdcParser::parse(tmp);
    fs::remove(tmp);
    REQUIRE(constraints.multicycle_paths.size() == 3);
    CHECK(constraints.multicycle_paths[0].cycles == 2);
    CHECK_FALSE(constraints.multicycle_paths[0].hold);
    CHECK_FALSE(constraints.multicycle_paths[0].start);
    CHECK_FALSE(constraints.multicycle_paths[0].end);
    CHECK(constraints.multicycle_paths[0].from == "clkA");
    CHECK(constraints.multicycle_paths[0].to == "clkB");
    CHECK(constraints.multicycle_paths[1].cycles == 1);
    CHECK(constraints.multicycle_paths[1].hold);
    // No -setup/-hold means setup; -start is recorded, not dropped.
    CHECK(constraints.multicycle_paths[2].cycles == 3);
    CHECK_FALSE(constraints.multicycle_paths[2].hold);
    CHECK(constraints.multicycle_paths[2].start);
    CHECK_FALSE(constraints.multicycle_paths[2].end);
    CHECK(constraints.skipped_multicycle_paths == 0);
    CHECK(constraints.warnings.empty());
}

TEST_CASE("SDC: multicycle reference and zero hold are independent of option order", "[cdc][sdc][multicycle]") {
    const auto path = writeTempSdc("set_multicycle_path 0 -hold -end -from [get_clocks a] -to [get_clocks b]\n"
                                   "set_multicycle_path -start -hold 0 -from [get_clocks b] -to [get_clocks a]\n"
                                   "set_multicycle_path -setup 1 -from [get_clocks a] -to [get_clocks b]\n"
                                   "set_multicycle_path 0 -from [get_clocks a] -to [get_clocks b]\n"
                                   "set_multicycle_path -hold -1 -from [get_clocks a] -to [get_clocks b]\n"
                                   "set_multicycle_path 2 -end -start -from [get_clocks a] -to [get_clocks b]\n"
                                   "set_multicycle_path 2 -end -end -from [get_clocks a] -to [get_clocks b]\n");
    const auto sdc = SdcParser::parse(path);
    fs::remove(path);
    REQUIRE(sdc.multicycle_paths.size() == 3);
    CHECK(sdc.skipped_multicycle_paths == 4);
    CHECK(sdc.multicycle_paths[0].hold);
    CHECK(sdc.multicycle_paths[0].cycles == 0);
    CHECK_FALSE(sdc.multicycle_paths[0].start);
    CHECK(sdc.multicycle_paths[0].end);
    CHECK(sdc.multicycle_paths[1].hold);
    CHECK(sdc.multicycle_paths[1].cycles == 0);
    CHECK(sdc.multicycle_paths[1].start);
    CHECK_FALSE(sdc.multicycle_paths[1].end);
    CHECK_FALSE(sdc.multicycle_paths[2].start);
    CHECK_FALSE(sdc.multicycle_paths[2].end);
}

TEST_CASE("SDC: multicycle parser rejects non-clock or malformed declarations", "[cdc][sdc][multicycle]") {
    auto tmp = fs::temp_directory_path() / "test_multicycle_unsupported.sdc";
    {
        std::ofstream ofs(tmp);
        ofs << "set_multicycle_path 2 -setup -from [get_pins clkA] -to [get_clocks clkB]\n"
            << "set_multicycle_path 2 -setup -from [get_clocks clkA] -through [get_pins u_mid/D] -to [get_clocks clkB]\n"
            << "set_multicycle_path 0 -setup -from [get_clocks clkA] -to [get_clocks clkB]\n"
            << "set_multicycle_path 2.5 -setup -from [get_clocks clkA] -to [get_clocks clkB]\n"
            << "set_multicycle_path -setup -from [get_clocks clkA] -to [get_clocks clkB]\n"
            << "set_multicycle_path 2 -setup -hold -from [get_clocks clkA] -to [get_clocks clkB]\n"
            << "set_multicycle_path 2 -rise -from [get_clocks clkA] -to [get_clocks clkB]\n";
    }
    auto constraints = SdcParser::parse(tmp);
    fs::remove(tmp);
    CHECK(constraints.multicycle_paths.empty());
    CHECK(constraints.skipped_multicycle_paths == 7);
}

TEST_CASE("SDC: multiple false_paths in one file", "[cdc][sdc]") {
    auto tmp = fs::temp_directory_path() / "test_multiple_false_paths.sdc";
    {
        std::ofstream ofs(tmp);
        ofs << "set_false_path -from [get_clocks clkA] -to [get_clocks clkB]\n"
            << "set_false_path -from [get_clocks clkC] -to [get_clocks clkD]\n"
            << "set_false_path -from [get_clocks clkE] -to [get_clocks clkF]\n";
    }
    auto constraints = SdcParser::parse(tmp);
    fs::remove(tmp);

    REQUIRE(constraints.false_paths.size() == 3);
    CHECK(constraints.false_paths[0].from == "clkA");
    CHECK(constraints.false_paths[0].to == "clkB");
    CHECK(constraints.false_paths[1].from == "clkC");
    CHECK(constraints.false_paths[1].to == "clkD");
    CHECK(constraints.false_paths[2].from == "clkE");
    CHECK(constraints.false_paths[2].to == "clkF");
}

TEST_CASE("SDC: mixed get_ports/get_pins/get_clocks in false_path", "[cdc][sdc]") {
    auto tmp = fs::temp_directory_path() / "test_mixed_get_targets.sdc";
    {
        std::ofstream ofs(tmp);
        ofs << "set_false_path -from [get_ports clkA] -to [get_pins clkB]\n";
    }
    auto constraints = SdcParser::parse(tmp);
    fs::remove(tmp);

    REQUIRE(constraints.false_paths.size() == 1);
    CHECK(constraints.false_paths[0].from == "clkA");
    CHECK(constraints.false_paths[0].to == "clkB");
    CHECK_FALSE(constraints.false_paths[0].clock_to_clock);
}

TEST_CASE("SDC: set_clock_groups with single group", "[cdc][sdc]") {
    auto tmp = fs::temp_directory_path() / "test_clock_groups_single.sdc";
    {
        std::ofstream ofs(tmp);
        ofs << "set_clock_groups -asynchronous -group {clk_a}\n";
    }
    auto constraints = SdcParser::parse(tmp);
    fs::remove(tmp);

    REQUIRE(constraints.clock_groups.size() == 1);
    CHECK(constraints.clock_groups[0].type == SdcClockGroup::Type::Asynchronous);
    REQUIRE(constraints.clock_groups[0].groups.size() == 1);
    REQUIRE(constraints.clock_groups[0].groups[0].size() == 1);
    CHECK(constraints.clock_groups[0].groups[0][0] == "clk_a");
}

TEST_CASE("SDC: set_false_path bidirectional", "[cdc][sdc]") {
    auto tmp = fs::temp_directory_path() / "test_false_path_bidirectional.sdc";
    {
        std::ofstream ofs(tmp);
        ofs << "set_false_path -from [get_clocks clkA] -to [get_clocks clkB]\n"
            << "set_false_path -from [get_clocks clkB] -to [get_clocks clkA]\n";
    }
    auto constraints = SdcParser::parse(tmp);
    fs::remove(tmp);

    REQUIRE(constraints.false_paths.size() == 2);
    CHECK(constraints.false_paths[0].from == "clkA");
    CHECK(constraints.false_paths[0].to == "clkB");
    CHECK(constraints.false_paths[1].from == "clkB");
    CHECK(constraints.false_paths[1].to == "clkA");
}

TEST_CASE("CDC SdcParser: SGDC reset levels refer to scoped signals", "[cdc][sdc][sgdc]") {
    auto path = writeTempSdc("current_design top\n"
                             "clock -name top.clk_a -domain A -period 10 -edge {0 5}\n"
                             "reset -name top.por_n -value 0\n"
                             "reset -value 1 -name \"u_b/clear\" -async\n"
                             "reset -sync -name u_c/srst_n -value 0\n");
    const auto sdc = SdcParser::parseSgdc(path, "top");
    fs::remove(path);
    REQUIRE(sdc.error.empty());
    CHECK(sdc.warnings.empty());
    REQUIRE(sdc.resets.size() == 3);
    CHECK(sdc.resets[0].path == "top.por_n");
    CHECK_FALSE(sdc.resets[0].high);
    CHECK_FALSE(sdc.resets[0].synchronous);
    CHECK(sdc.resets[0].line == 3);
    CHECK(sdc.resets[1].path == "top.u_b.clear");
    CHECK(sdc.resets[1].high);
    CHECK_FALSE(sdc.resets[1].synchronous);
    CHECK(sdc.resets[2].path == "top.u_c.srst_n");
    CHECK_FALSE(sdc.resets[2].high);
    CHECK(sdc.resets[2].synchronous);
}

TEST_CASE("CDC SdcParser: SGDC reset rejects conflicting sync/async flags", "[cdc][sdc][sgdc]") {
    for (const std::string& bad : {
             "reset -name por_n -value 0 -sync -async\n",
             "reset -name por_n -value 0 -sync -sync\n",
             "reset -name por_n -value 0 -unknown\n",
         }) {
        auto path = writeTempSdc("clock -name clk_a\n" + bad);
        const auto sdc = SdcParser::parseSgdc(path, "top");
        fs::remove(path);
        INFO("SGDC reset: " << bad);
        CHECK_FALSE(sdc.error.empty());
    }
}

TEST_CASE("CDC SdcParser: SGDC set_case_analysis parses and validates targets", "[cdc][sdc][sgdc]") {
    auto path = writeTempSdc("current_design top\n"
                             "clock -name top.clk_a -domain A -period 10\n"
                             "set_case_analysis -name top.u_cg.en_o -value 1\n"
                             "set_case_analysis -value 0 -name \"u_sub/mode[0]\"\n");
    const auto sdc = SdcParser::parseSgdc(path, "top");
    fs::remove(path);
    REQUIRE(sdc.error.empty());
    CHECK(sdc.warnings.empty());
    REQUIRE(sdc.sgdc_case_analysis.size() == 2);
    CHECK(sdc.sgdc_case_analysis[0].path == "top.u_cg.en_o");
    CHECK(sdc.sgdc_case_analysis[0].high);
    CHECK(sdc.sgdc_case_analysis[0].line == 3);
    CHECK(sdc.sgdc_case_analysis[1].path == "top.u_sub.mode[0]");
    CHECK_FALSE(sdc.sgdc_case_analysis[1].high);

    for (const std::string& bad : {
             "set_case_analysis -name u_cg.en_o\n",
             "set_case_analysis -name u_cg.en_o -value 2\n",
             "set_case_analysis -name u_cg.* -value 1\n",
             "set_case_analysis -name top.u_cg.en_o -value 1\nset_case_analysis -name u_cg/en_o -value 0\n",
         }) {
        auto badPath = writeTempSdc("clock -name clk_a\n" + bad);
        const auto badSdc = SdcParser::parseSgdc(badPath, "top");
        fs::remove(badPath);
        INFO("SGDC set_case_analysis: " << bad);
        CHECK_FALSE(badSdc.error.empty());
    }
}

TEST_CASE("CDC SdcParser: SGDC quasi_static normalizes paths, globs, and brace lists", "[cdc][sdc][sgdc]") {
    auto path = writeTempSdc("current_design top\n"
                             "clock -name top.clk_a -domain A -period 10\n"
                             "quasi_static -name top.u_cfg.mode_q\n"
                             "quasi_static -name \"u_reg/u_ctrl/*\"\n"
                             "quasi_static -name {u_a.q \"u_b/gen[0].r\" *.u_bank.*}\n");
    const auto sdc = SdcParser::parseSgdc(path, "top");
    fs::remove(path);
    REQUIRE(sdc.error.empty());
    CHECK(sdc.warnings.empty());
    REQUIRE(sdc.quasi_statics.size() == 5);
    CHECK(sdc.quasi_statics[0].signal == "top.u_cfg.mode_q");
    CHECK(sdc.quasi_statics[0].line == 3);
    CHECK(sdc.quasi_statics[1].signal == "top.u_reg.u_ctrl.*");
    CHECK(sdc.quasi_statics[1].line == 4);
    CHECK(sdc.quasi_statics[2].signal == "top.u_a.q");
    CHECK(sdc.quasi_statics[2].line == 5);
    CHECK(sdc.quasi_statics[3].signal == "top.u_b.gen[0].r");
    CHECK(sdc.quasi_statics[3].line == 5);
    CHECK(sdc.quasi_statics[4].signal == "*.u_bank.*");
    CHECK(sdc.quasi_statics[4].line == 5);
}

TEST_CASE("CDC SdcParser: SGDC quasi_static rejects invalid or duplicate entries", "[cdc][sdc][sgdc]") {
    const std::vector<std::string> badCases = {
        "quasi_static\n",
        "quasi_static -name\n",
        "quasi_static -name a -value 0\n",
        "quasi_static -name {}\n",
        "quasi_static -name [get_nets a]\n",
        "quasi_static -name top..a\n",
        "quasi_static -name .a\n",
        "quasi_static -name a.\n",
        "quasi_static -name {a {b}}\n",
        "quasi_static -name top.u_a.q\nquasi_static -name u_a/q\n",
    };
    for (const auto& body : badCases) {
        auto path = writeTempSdc("clock -name clk_a\n" + body);
        const auto sdc = SdcParser::parseSgdc(path, "top");
        fs::remove(path);
        INFO("SGDC body: " << body);
        CHECK_FALSE(sdc.error.empty());
    }
}

TEST_CASE("CDC SdcParser: SGDC quasi_static and set_case_analysis are accepted in connectivity mode",
          "[cdc][sdc][sgdc]") {
    auto path = writeTempSdc("current_design top\n"
                             "clock -name top.clk_a -domain A -period 10\n"
                             "reset -name top.rst_n -value 0 -sync\n"
                             "set_case_analysis -name top.u_cg.en_o -value 1\n"
                             "quasi_static -name top.u_cfg.*\n"
                             "require_path -from top.u0.o -to top.r0.i\n");
    const auto sdc = SdcParser::parseSgdc(path, "top", SdcParser::SgdcMode::Connectivity);
    fs::remove(path);
    REQUIRE(sdc.error.empty());
    REQUIRE(sdc.resets.size() == 1);
    CHECK(sdc.resets[0].synchronous);
    REQUIRE(sdc.sgdc_case_analysis.size() == 1);
    CHECK(sdc.sgdc_case_analysis[0].path == "top.u_cg.en_o");
    REQUIRE(sdc.quasi_statics.size() == 1);
    CHECK(sdc.quasi_statics[0].signal == "top.u_cfg.*");
    REQUIRE(sdc.paths.size() == 1);
}

TEST_CASE("CDC SdcParser: comments and empty file are tolerated", "[cdc][sdc]") {
    auto path = writeTempSdc("# comment only\n\n");
    auto sdc = SdcParser::parse(path);
    fs::remove(path);

    CHECK(sdc.clocks.empty());
    CHECK(sdc.generated_clocks.empty());
    CHECK(sdc.clock_groups.empty());
}
