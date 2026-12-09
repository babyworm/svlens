// Usage-review regressions for CDC analysis: SDC source objects that match
// nothing in the design (cdc-18) and trusted synchronizer cells (cdc-01).
#include <catch2/catch_test_macros.hpp>

#include "sv-cdccheck/clock_tree.h"
#include "sv-cdccheck/connectivity.h"
#include "sv-cdccheck/crossing_detector.h"
#include "sv-cdccheck/ff_classifier.h"
#include "sv-cdccheck/report_generator.h"
#include "sv-cdccheck/sdc_parser.h"
#include "sv-cdccheck/sync_verifier.h"

#include <slang/ast/Compilation.h>
#include <slang/syntax/SyntaxTree.h>

#include <filesystem>
#include <fstream>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace sv_cdccheck;

namespace {

fs::path writeTemp(const std::string& content, const std::string& suffix) {
    static int counter = 0;
    auto path = fs::temp_directory_path() / ("svlens_cdc_usage_analysis_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + suffix);
    std::ofstream(path, std::ios::binary) << content;
    return path;
}

std::unique_ptr<slang::ast::Compilation> compileSV(const std::string& source) {
    auto tree = slang::syntax::SyntaxTree::fromText(source);
    auto compilation = std::make_unique<slang::ast::Compilation>();
    compilation->addSyntaxTree(tree);
    compilation->getRoot();
    return compilation;
}

} // namespace

TEST_CASE("CDC usage: SDC create_clock target typo is named", "[cdc][sdc][usage]") {
    auto compilation = compileSV(R"(
        module sdc_target_top(input logic clk_a, input logic d, output logic q);
            always_ff @(posedge clk_a) q <= d;
        endmodule
    )");
    auto path = writeTemp("create_clock -name a -period 10 [get_ports clk_a]\n"
                          "create_clock -name b -period 10 [get_ports clk_aa]\n",
                          ".sdc");
    auto sdc = SdcParser::parse(path);
    fs::remove(path);
    ClockDatabase db;
    ClockTreeAnalyzer analyzer(*compilation, db);
    analyzer.loadSdc(sdc);
    const auto diagnostics = analyzer.checkSdcTargets();
    REQUIRE(diagnostics.size() == 1);
    CHECK(diagnostics[0].line == 2);
    CHECK(diagnostics[0].message.find("get_ports 'clk_aa' matches no port") != std::string::npos);
}

TEST_CASE("CDC usage: capture inside a registered sync cell is a sync_cell INFO", "[cdc][sync][usage]") {
    auto compilation = compileSV(R"(
        module vendor_sync(input logic clk_i, input logic d_i, output logic q_o);
            always_ff @(posedge clk_i) q_o <= d_i;
        endmodule
        module sync_cell_unit(input logic clk_a, input logic clk_b, input logic d, output logic s);
            logic q_a;
            always_ff @(posedge clk_a) q_a <= d;
            vendor_sync u_sync(.clk_i(clk_b), .d_i(q_a), .q_o(s));
        endmodule
    )");
    ClockDatabase db;
    ClockTreeAnalyzer analyzer(*compilation, db);
    analyzer.analyze();
    FFClassifier classifier(*compilation, db);
    classifier.analyze();
    ConnectivityBuilder connectivity(*compilation, classifier.getFFNodes());
    connectivity.analyze();
    auto edges = connectivity.getEdges();

    auto classify = [&](std::vector<std::string> cells) {
        CrossingDetector detector(edges, db);
        detector.analyze();
        auto crossings = detector.getCrossings();
        SyncVerifier verifier(crossings, classifier.getFFNodes(), edges, &db);
        verifier.setSyncCellInstances(std::move(cells));
        verifier.analyze();
        return crossings;
    };

    auto plain = classify({});
    REQUIRE(plain.size() == 1);
    CHECK(plain[0].category == ViolationCategory::Violation);

    auto trusted = classify({"sync_cell_unit.u_sync"});
    REQUIRE(trusted.size() == 1);
    CHECK(trusted[0].category == ViolationCategory::Info);
    CHECK(trusted[0].sync_type == SyncType::SyncCell);
    CHECK(trusted[0].rationale.find("sync_cell_unit.u_sync") != std::string::npos);
    CHECK(std::string(ReportGenerator::syncTypeName(trusted[0].sync_type)) == "sync_cell");

    // A different instance path with the same prefix text is not trusted.
    auto other = classify({"sync_cell_unit.u_syn"});
    REQUIRE(other.size() == 1);
    CHECK(other[0].category == ViolationCategory::Violation);
}
