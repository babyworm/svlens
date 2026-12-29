#include <catch2/catch_test_macros.hpp>
#include "sv-cdccheck/report_generator.h"
#include "sv-cdccheck/waiver.h"
#include "sv-cdccheck/types.h"
#include <slang/ast/Compilation.h>
#include <slang/ast/symbols/CompilationUnitSymbols.h>
#include <slang/syntax/SyntaxTree.h>
#include <slang/text/SourceManager.h>

#include <filesystem>
#include <fstream>
#include <tuple>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace sv_cdccheck;

static AnalysisResult makeCdcResult() {
    AnalysisResult result;

    auto sys = std::make_unique<ClockSource>();
    sys->name = "sys_clk";
    sys->type = ClockSource::Type::Primary;
    auto* sysPtr = result.clock_db.addSource(std::move(sys));
    auto* sysDom = result.clock_db.findOrCreateDomain(sysPtr, Edge::Posedge);

    auto ext = std::make_unique<ClockSource>();
    ext->name = "ext_clk";
    ext->type = ClockSource::Type::AutoDetected;
    auto* extPtr = result.clock_db.addSource(std::move(ext));
    auto* extDom = result.clock_db.findOrCreateDomain(extPtr, Edge::Posedge);

    result.clock_db.relationships.push_back({sysPtr, extPtr, DomainRelationship::Type::Asynchronous});

    CrossingReport violation;
    violation.id = "VIOLATION-001";
    violation.category = ViolationCategory::Violation;
    violation.severity = Severity::High;
    violation.source_signal = "top.u_a.q_data";
    violation.dest_signal = "top.u_b.q_data";
    violation.source_domain = sysDom;
    violation.dest_domain = extDom;
    violation.sync_type = SyncType::None;
    violation.recommendation = "Insert 2-FF synchronizer";
    violation.relationship = "asynchronous";
    violation.rationale = "Async domains require a synchronizer";
    result.crossings.push_back(violation);

    CrossingReport info;
    info.id = "INFO-001";
    info.category = ViolationCategory::Info;
    info.severity = Severity::Info;
    info.source_signal = "top.u_a.q_sync";
    info.dest_signal = "top.u_b.sync_ff2";
    info.source_domain = sysDom;
    info.dest_domain = extDom;
    info.sync_type = SyncType::TwoFF;
    info.relationship = "divided";
    info.rationale = "Related clocks share timing constraints";
    info.timing_basis_ns = 8.0;
    result.crossings.push_back(info);

    auto violationDest = std::make_unique<FFNode>();
    violationDest->hier_path = "top.u_b.q_data";
    violationDest->domain = extDom;
    violationDest->clock_path = "top.u_b.clk_i";
    violationDest->declared_path = violationDest->hier_path;
    result.ff_nodes.push_back(std::move(violationDest));

    return result;
}

static void addSvaSamplingFF(AnalysisResult& result, std::string path, ClockDomain* domain) {
    auto ff = std::make_unique<FFNode>();
    ff->hier_path = std::move(path);
    ff->domain = domain;
    ff->clock_path = "top.clk_b";
    ff->declared_path = ff->hier_path;
    result.ff_nodes.push_back(std::move(ff));
}

TEST_CASE("CDC ReportGenerator: counts reflect crossing categories", "[cdc][report]") {
    auto result = makeCdcResult();
    CHECK(result.violation_count() == 1);
    CHECK(result.info_count() == 1);
    CHECK(result.caution_count() == 0);
}

TEST_CASE("CDC ReportGenerator: markdown output contains summary and domains", "[cdc][report]") {
    auto result = makeCdcResult();
    result.crossings[0].sdc_false_path = true;
    result.crossings[0].sdc_max_delay_constraint_ns = 8.0;
    result.crossings[0].sdc_max_delay_datapath_only = true;
    ReportGenerator generator(result);

    auto path = fs::temp_directory_path() / "svlens_cdc_report.md";
    generator.generateMarkdown(path);

    std::ifstream ifs(path);
    REQUIRE(ifs.good());
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
    fs::remove(path);

    CHECK(content.find("# CDC Analysis Report") != std::string::npos);
    CHECK(content.find("VIOLATION | 1") != std::string::npos);
    CHECK(content.find("sys_clk") != std::string::npos);
    CHECK(content.find("ext_clk") != std::string::npos);
    CHECK(content.find("SDC False Path: timing excluded; CDC classification unchanged") != std::string::npos);
    CHECK(content.find("Declared SDC Max Delay: 8 ns (datapath only); not measured path delay") != std::string::npos);
}

TEST_CASE("CDC ReportGenerator: json output contains summary and crossing ids", "[cdc][report]") {
    auto result = makeCdcResult();
    result.clock_db.sources[0]->period_ns = 8.5;
    result.crossings[0].capture_conditions = {"en_i"};
    result.crossings[0].sdc_false_path = true;
    result.crossings[0].sdc_max_delay_constraint_ns = 8.0;
    result.crossings[0].sdc_max_delay_datapath_only = true;
    ReportGenerator generator(result);

    auto path = fs::temp_directory_path() / "svlens_cdc_report.json";
    generator.generateJSON(path);

    std::ifstream ifs(path);
    REQUIRE(ifs.good());
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
    fs::remove(path);

    CHECK(content.find("\"summary\"") != std::string::npos);
    CHECK(content.find("\"period_ns\": 8.5") != std::string::npos);
    CHECK(content.find("\"period_ns\": null") != std::string::npos);
    CHECK(content.find("\"violations\": 1") != std::string::npos);
    CHECK(content.find("VIOLATION-001") != std::string::npos);
    CHECK(content.find("INFO-001") != std::string::npos);
    CHECK(content.find("\"relationship\": \"asynchronous\"") != std::string::npos);
    CHECK(content.find("\"rationale\": \"Related clocks share timing constraints\"") != std::string::npos);
    CHECK(content.find("\"timing_basis_ns\": 8") != std::string::npos);
    CHECK(content.find("\"sdc_false_path\": true") != std::string::npos);
    CHECK(content.find("\"sdc_max_delay_constraint_ns\": 8") != std::string::npos);
    CHECK(content.find("\"sdc_max_delay_datapath_only\": true") != std::string::npos);
    CHECK(content.find("\"capture_conditions\": [\"en_i\"]") != std::string::npos);
}

static std::string readHoldReport(const fs::path& path) {
    std::ifstream file(path);
    REQUIRE(file.good());
    std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    fs::remove(path);
    return content;
}

TEST_CASE("CDC ReportGenerator: resolve nested instance pins and selected reset fields exactly", "[cdc][report]") {
    auto tree = slang::syntax::SyntaxTree::fromText(R"(module bridge(input logic src_req_i, output logic dst_req_o);
    assign dst_req_o = src_req_i;
endmodule
module top(input logic src_req_i);
    typedef struct packed {
        logic [1:0] rst_n;
    } resets_t;
    resets_t resets;
    for (genvar i = 0; i < 2; i++) begin : g
        bridge u_sync(.src_req_i, .dst_req_o());
    end
endmodule
)");
    slang::ast::Compilation compilation;
    compilation.addSyntaxTree(tree);
    const auto tops = compilation.getRoot().topInstances;
    REQUIRE(tops.size() == 1);
    AnalysisResult result;
    result.top = tops.front();
    result.sourceManager = compilation.getSourceManager();
    REQUIRE(result.sourceManager);
    EndpointLocations index(result);
    for (const auto& [path, line] : {std::pair{"top.src_req_i", 4},
                                     {"top.g[1].u_sync.src_req_i", 1},
                                     {"top.g[0].u_sync.dst_req_o", 1},
                                     {"top.resets.rst_n[1]", 6}}) {
        CAPTURE(path);
        const auto location = index.location(path);
        REQUIRE(location.valid());
        CHECK(result.sourceManager->getLineNumber(location) == line);
        CHECK(index.writeSites(path).empty());
    }
    for (const auto* path :
         {"other.src_req_i", "top.g[2].u_sync.src_req_i", "top.g[1].missing.src_req_i", "top.resets.rst_n[2]",
          "top.resets.rst_n[0]oops", "top.resets.no_such_field", "top.g[1].u_sync"}) {
        CAPTURE(path);
        CHECK_FALSE(index.location(path).valid());
    }
}

TEST_CASE("CDC ReportGenerator: distinguish the next operation cost from a retry limit", "[cdc][report][hold]") {
    auto result = makeCdcResult();
    auto& hold = result.crossings.front().hold_check.emplace();
    hold.status = HoldCheck::Status::Unproven;
    hold.step_limit = std::make_shared<HoldCheck::StepLimit>(HoldCheck::StepLimit{"transition", 8191, 34, 8158, 0});
    CHECK(holdLimitAdvice(hold).find("--data-hold-focus") != std::string::npos);
    hold.focused_retry = std::make_shared<HoldCheck::FocusedRetry>(8191, 16777216, 2);
    CHECK(holdLimitAdvice(hold).find("--data-hold-focus") == std::string::npos);
    hold.resource_limit = std::make_shared<HoldCheck::ResourceLimit>(
        HoldCheck::ResourceLimit{"variables", "transition", 8192, 16777216, 16420, 0, 0});
    auto path = fs::temp_directory_path() / ("svlens_cdc_steps_" + std::to_string(getpid()));
    REQUIRE(ReportGenerator(result).generateMarkdown(path));
    const auto md = readHoldReport(path);
    CHECK(md.find("The next operation requested 8158 steps with 8157 remaining.") != std::string::npos);
    CHECK(md.find("Focused data-hold retry with 16777216 steps per check (previously 8191)") != std::string::npos);
    CHECK(md.find("Checks at this destination sharing extra steps: 2") != std::string::npos);
    CHECK(md.find("A retry stopped during transition at the variables limit of 8192") != std::string::npos);
}

TEST_CASE("CDC ReportGenerator: conditional hold includes the initial state and reset sequence",
          "[cdc][report][hold]") {
    auto result = makeCdcResult();
    auto& hold = result.crossings.front().hold_check.emplace();
    hold.status = HoldCheck::Status::Conditional;
    hold.reason = "Capture depends on the initial state";
    hold.assumptions = {"rst_n held low"};
    hold.trace = {"launch data", "capture changed data"};
    auto reach = std::make_shared<HoldCheck::InitialStateReachability>();
    reach->power_up = {"top.q=1"};
    reach->reset_inputs = {"top.en=0"};
    reach->reset_edges = {"src", "src", "dst"};
    reach->release_state = {"top.q=0"};
    hold.initial_state_reachability = reach;
    ReportGenerator generator(result);
    auto path = fs::temp_directory_path() / ("svlens_cdc_hold_" + std::to_string(getpid()));
    auto readReport = [&] { return readHoldReport(path); };

    REQUIRE(generator.generateJSON(path));
    const auto json = readReport();
    CHECK(json.find(R"("hold_check": {"status": "conditional")") != std::string::npos);
    CHECK(json.find("fanout_check") == std::string::npos);
    CHECK(json.find(R"("assumptions": ["rst_n held low"])") != std::string::npos);
    CHECK(json.find(R"("trace": ["launch data", "capture changed data"])") != std::string::npos);
    CHECK(json.find(R"("initial_state_reachability": {"power_up": ["top.q=1"], "reset_inputs": ["top.en=0"], )"
                    R"("reset_edges": ["src", "src", "dst"], "release_state": ["top.q=0"]})") != std::string::npos);

    REQUIRE(generator.generateHTML(path));
    const auto html = readReport();
    CHECK(html.find("Initial State Reachability") != std::string::npos);
    CHECK(html.find(R"("reset_edges": ["src", "src", "dst"])") != std::string::npos);

    REQUIRE(generator.generateMarkdown(path));
    const auto md = readReport();
    REQUIRE(generator.generateSVA(path));
    const auto sva = readReport();
    for (const auto* report : {&md, &sva}) {
        CHECK(report->find("conditional. Capture depends on the initial state") != std::string::npos);
        CHECK(report->find("Initial State Reachability") != std::string::npos);
        CHECK(report->find("Power-up: top.q=1") != std::string::npos);
        CHECK(report->find("Reset inputs: top.en=0") != std::string::npos);
        CHECK(report->find("Reset edges: src, src, dst") != std::string::npos);
        CHECK(report->find("Release state: top.q=0") != std::string::npos);
        CHECK(report->find("Assumed: rst_n held low") != std::string::npos);
        CHECK(report->find("2. capture changed data") != std::string::npos);
    }

    reach->reset_edges.clear();
    REQUIRE(generator.generateJSON(path));
    CHECK(readReport().find(R"("reset_edges": [])") != std::string::npos);
    hold.status = HoldCheck::Status::Unproven;
    hold.initial_state_reachability.reset();
    REQUIRE(generator.generateJSON(path));
    CHECK(readReport().find("initial_state_reachability") == std::string::npos);
}

TEST_CASE("CDC ReportGenerator: fanout sensitivity keeps hold unproven and isolates the experiment",
          "[cdc][report][hold]") {
    auto result = makeCdcResult();
    auto& hold = result.crossings.front().hold_check.emplace();
    hold.reason = "Early synchronizer fanout.";
    auto fan = std::make_shared<HoldCheck::FanoutCheck>();
    fan->source = "tx.req";
    fan->stage = "rx.r1";
    fan->delayed_sampler = "rx.r2";
    fan->other_sampler = "rx.ack";
    fan->split_edge = 3;
    fan->old_value = true;
    fan->startup = {{"rx.r1=0"}, {"rst_n=0"}, {"src", "dst"}, {"rx.r1=0"}};
    fan->assumptions = {"One delayed sample."};
    fan->trace = {"launch request", "sample request", "split samples", "launch data", "capture changed data"};
    hold.fanout_check = fan;
    ReportGenerator generator(result);
    auto path = fs::temp_directory_path() / ("svlens_cdc_fanout_" + std::to_string(getpid()));

    REQUIRE(generator.generateJSON(path));
    const auto json = readHoldReport(path);
    CHECK(json.find(R"("hold_check": {"status": "unproven", "reason": "Early synchronizer fanout.", )"
                    R"("assumptions": [], "trace": [], "fanout_check": {)") != std::string::npos);
    CHECK(json.find(R"("source": "tx.req", "stage": "rx.r1", "delayed_sampler": "rx.r2", "other_sampler": "rx.ack", )"
                    R"("split_edge": 3, "old_value": true)") != std::string::npos);
    CHECK(json.find("\"delayed_value\"") == std::string::npos);
    CHECK(json.find("\"other_value\"") == std::string::npos);
    CHECK(json.find(R"("startup": {"power_up": ["rx.r1=0"], "reset_inputs": ["rst_n=0"], )"
                    R"("reset_edges": ["src", "dst"], "release_state": ["rx.r1=0"]})") != std::string::npos);
    CHECK(json.find(R"("assumptions": ["One delayed sample."], "trace": ["launch request")") != std::string::npos);
    CHECK(json.find("initial_state_reachability") == std::string::npos);

    REQUIRE(generator.generateHTML(path));
    const auto html = readHoldReport(path);
    CHECK(html.find("Fanout Sensitivity") != std::string::npos);
    CHECK(html.find("hold?.fanout_check") != std::string::npos);
    CHECK(html.find("fan?.trace") != std::string::npos);

    REQUIRE(generator.generateMarkdown(path));
    const auto md = readHoldReport(path);
    REQUIRE(generator.generateSVA(path));
    const auto sva = readHoldReport(path);
    for (const auto* report : {&md, &sva}) {
        CHECK(report->find("unproven. Early synchronizer fanout.") != std::string::npos);
        CHECK(report->find("Fanout Sensitivity") != std::string::npos);
        CHECK(report->find("tx.req") != std::string::npos);
        CHECK(report->find("rx.r1") != std::string::npos);
        CHECK(report->find("edge 3") != std::string::npos);
        CHECK(report->find("rx.r2=1") != std::string::npos);
        CHECK(report->find("rx.ack=0") != std::string::npos);
        CHECK(report->find("both samplers") != std::string::npos);
        CHECK(report->find("Reset edges: src, dst") != std::string::npos);
        CHECK(report->find("Assumed: One delayed sample.") != std::string::npos);
        CHECK(report->find("5. capture changed data") != std::string::npos);
        CHECK(report->find("Counterexample:") == std::string::npos);
    }

    fan->old_value = false;
    REQUIRE(generator.generateJSON(path));
    CHECK(readHoldReport(path).find(R"("old_value": false)") != std::string::npos);
    REQUIRE(generator.generateMarkdown(path));
    CHECK(readHoldReport(path).find("rx.r2=0") != std::string::npos);

    // One reader inverts, so the stored bits can agree despite the split.
    fan->delayed_value = true;
    fan->other_value = true;
    REQUIRE(generator.generateJSON(path));
    CHECK(readHoldReport(path).find(R"("old_value": false, "delayed_value": true, "other_value": true)") !=
          std::string::npos);
    REQUIRE(generator.generateMarkdown(path));
    CHECK(readHoldReport(path).find("rx.r2=1 and rx.ack=1") != std::string::npos);
}

TEST_CASE("CDC ReportGenerator: source_groups folds crossings by source without dropping any",
          "[cdc][report][source_groups]") {
    auto result = makeCdcResult(); // VIOLATION from top.u_a.q_data, INFO from top.u_a.q_sync
    auto addCrossing = [&](const char* id, ViolationCategory category, const char* source) {
        CrossingReport c;
        c.id = id;
        c.category = category;
        c.source_signal = source;
        c.dest_signal = "top.u_b.q_data";
        c.source_domain = result.clock_db.domains[0].get();
        c.dest_domain = result.clock_db.domains[1].get();
        result.crossings.push_back(c);
    };
    // One source exploding downstream: 2 more findings plus an INFO row.
    addCrossing("VIOLATION-002", ViolationCategory::Violation, "top.u_a.q_data");
    addCrossing("CAUTION-001", ViolationCategory::Caution, "top.u_a.q_data");
    addCrossing("INFO-002", ViolationCategory::Info, "top.u_a.q_data");
    // More rows, but no violation: ranks below the violating source.
    addCrossing("CAUTION-002", ViolationCategory::Caution, "top.u_c.q");
    addCrossing("CAUTION-003", ViolationCategory::Caution, "top.u_c.q");
    addCrossing("CAUTION-004", ViolationCategory::Caution, "top.u_c.q");

    auto readReport = [&](bool json) {
        auto path =
            fs::temp_directory_path() / (json ? "svlens_cdc_source_groups.json" : "svlens_cdc_source_groups.md");
        ReportGenerator generator(result);
        REQUIRE((json ? generator.generateJSON(path) : generator.generateMarkdown(path)));
        std::ifstream ifs(path);
        REQUIRE(ifs.good());
        std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        fs::remove(path);
        return content;
    };

    const auto json = readReport(true);
    CHECK(json.find("\"version\": \"1.8\"") != std::string::npos);
    // Summary and every crossing row are untouched by the folding.
    CHECK(json.find("\"violations\": 2") != std::string::npos);
    CHECK(json.find("\"cautions\": 4") != std::string::npos);
    for (const auto& c : result.crossings)
        CHECK(json.find("\"id\": \"" + c.id + "\"") != std::string::npos);
    const auto worst = json.find("{\"source\": \"top.u_a.q_data\", \"violations\": 2, \"cautions\": 1, "
                                 "\"conventions\": 0, \"info\": 1, \"waived\": 0, \"total\": 4}");
    const auto cautionOnly = json.find("{\"source\": \"top.u_c.q\", \"violations\": 0, \"cautions\": 3, "
                                       "\"conventions\": 0, \"info\": 0, \"waived\": 0, \"total\": 3}");
    const auto infoOnly = json.find("{\"source\": \"top.u_a.q_sync\", \"violations\": 0, \"cautions\": 0, "
                                    "\"conventions\": 0, \"info\": 1, \"waived\": 0, \"total\": 1}");
    REQUIRE(worst != std::string::npos);
    REQUIRE(cautionOnly != std::string::npos);
    REQUIRE(infoOnly != std::string::npos);
    CHECK(worst < cautionOnly);
    CHECK(cautionOnly < infoOnly);

    const auto md = readReport(false);
    CHECK(md.find("## Findings by Source") != std::string::npos);
    CHECK(md.find("| top.u_a.q_data | 2 | 1 | 0 |") != std::string::npos);
    CHECK(md.find("| top.u_c.q | 0 | 3 | 0 |") != std::string::npos);
    // The INFO-only source is not a finding; its crossing is still listed.
    CHECK(md.find("| top.u_a.q_sync |") == std::string::npos);
    CHECK(md.find("### VIOLATION-002") != std::string::npos);
}

TEST_CASE("CDC ReportGenerator: findings-by-source table lists the top 20 sources", "[cdc][report][source_groups]") {
    auto result = makeCdcResult();
    result.crossings.clear();
    for (int i = 0; i < 25; ++i) {
        CrossingReport c;
        c.id = "VIOLATION-" + std::to_string(i + 1);
        c.category = ViolationCategory::Violation;
        c.source_signal = "top.u" + std::string(i < 10 ? "0" : "") + std::to_string(i) + ".q";
        c.dest_signal = "top.u_b.q_data";
        result.crossings.push_back(c);
    }
    auto path = fs::temp_directory_path() / "svlens_cdc_source_groups_top20.md";
    REQUIRE(ReportGenerator(result).generateMarkdown(path));
    std::ifstream ifs(path);
    REQUIRE(ifs.good());
    const std::string md((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    fs::remove(path);

    const auto begin = md.find("## Findings by Source");
    const auto end = md.find("## Clock Domains");
    REQUIRE(begin != std::string::npos);
    REQUIRE(end != std::string::npos);
    const auto table = md.substr(begin, end - begin);
    CHECK(table.find("Showing the top 20 of 25 source(s) with findings") != std::string::npos);
    CHECK(table.find("| top.u19.q | 1 | 0 | 0 |") != std::string::npos);
    CHECK(table.find("top.u20.q") == std::string::npos);
    // Truncation is display-only: crossing 21 is still in the report.
    CHECK(md.find("- Source: top.u20.q") != std::string::npos);
}

TEST_CASE("CDC ReportGenerator: no crossings means empty source_groups and no findings table",
          "[cdc][report][source_groups]") {
    AnalysisResult result;
    auto jsonPath = fs::temp_directory_path() / "svlens_cdc_source_groups_empty.json";
    auto mdPath = fs::temp_directory_path() / "svlens_cdc_source_groups_empty.md";
    REQUIRE(ReportGenerator(result).generateJSON(jsonPath));
    REQUIRE(ReportGenerator(result).generateMarkdown(mdPath));
    std::ifstream jsonIfs(jsonPath), mdIfs(mdPath);
    const std::string json((std::istreambuf_iterator<char>(jsonIfs)), std::istreambuf_iterator<char>());
    const std::string md((std::istreambuf_iterator<char>(mdIfs)), std::istreambuf_iterator<char>());
    fs::remove(jsonPath);
    fs::remove(mdPath);
    CHECK(json.find("\"source_groups\": []") != std::string::npos);
    CHECK(md.find("## Findings by Source") == std::string::npos);
}

TEST_CASE("CDC ReportGenerator: waiver template suggests one grouped entry per exploding source",
          "[cdc][report][waiver][suggest]") {
    auto result = makeCdcResult();
    result.crossings.clear();
    auto* sysDom = result.clock_db.domains[0].get();
    auto* extDom = result.clock_db.domains[1].get();
    auto add = [&](const char* id, ViolationCategory category, const char* source, const char* dest,
                   ClockDomain* destDomain, const char* rule) {
        CrossingReport c;
        c.id = id;
        c.category = category;
        c.source_signal = source;
        c.dest_signal = dest;
        c.source_domain = sysDom;
        c.dest_domain = destDomain;
        c.rule = rule;
        result.crossings.push_back(c);
    };
    // One source exploding into three dests across two domains and rules,
    // plus non-open rows from the same source that "src -> *" also waives.
    add("VIOLATION-1", ViolationCategory::Violation, "top.u_fifo.storage", "top.u_b.q1", extDom, "Ac_cdc01");
    add("VIOLATION-2", ViolationCategory::Violation, "top.u_fifo.storage", "top.u_b.q2", extDom, "Ac_cdc01");
    add("VIOLATION-3", ViolationCategory::Violation, "top.u_fifo.storage", "top.u_c.q3", sysDom, "Ac_cdc02");
    add("CAUTION-1", ViolationCategory::Caution, "top.u_fifo.storage", "top.u_b.q4", extDom, "Ac_cdc04");
    add("INFO-1", ViolationCategory::Info, "top.u_fifo.storage", "top.u_b.q5", extDom, "");
    // A lone finding stays an exact crossing; grouping would only widen it.
    add("VIOLATION-4", ViolationCategory::Violation, "top.u_lone.q", "top.u_b.q6", extDom, "Ac_cdc01");

    auto path = fs::temp_directory_path() / ("svlens_waiver_suggest_" + std::to_string(::getpid()) + ".yaml");
    REQUIRE(ReportGenerator(result).generateWaiverTemplate(path, /*includeCautions=*/false));
    std::ifstream ifs(path);
    const std::string yaml((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    ifs.close();

    // 4 open findings fold into 2 entries, grouped source first.
    CHECK(yaml.find("4 open finding(s) in 2 entries: 1 grouped suggestion(s) covering 3 finding(s), "
                    "1 single exact crossing(s)") != std::string::npos);
    CHECK(yaml.find("SUGGESTED GROUP: 3 open finding(s) from this source (3 VIOLATION, 0 CAUTION); "
                    "rules: Ac_cdc01, Ac_cdc02") != std::string::npos);
    CHECK(yaml.find("distinct dest(s): 3") != std::string::npos);
    CHECK(yaml.find("Entries up to here cover 3/4 open finding(s) (75.0%)") != std::string::npos);
    // Collateral is stated, not hidden: the CAUTION and INFO rows go too.
    CHECK(yaml.find("Also waives 2 non-open crossing(s) from this source: 1 CAUTION, 1 INFO") != std::string::npos);
    CHECK(yaml.find("WARNING: mixed rules and/or dest domains") != std::string::npos);
    const auto grouped = yaml.find("crossing: \"top.u_fifo.storage -> *\"");
    const auto single = yaml.find("crossing: \"top.u_lone.q -> top.u_b.q6\"");
    REQUIRE(grouped != std::string::npos);
    REQUIRE(single != std::string::npos);
    CHECK(grouped < single);
    CHECK(yaml.find("WAIVE-003") == std::string::npos);

    // A suggestion waives nothing until reviewed: empty reasons are rejected.
    WaiverManager unreviewed;
    CHECK_FALSE(unreviewed.loadFile(path.string()));
    CHECK(unreviewed.error().find("empty 'reason'") != std::string::npos);

    // Once reasons are filled in, the grouped entry matches every dest from
    // the source (and no other source), the single entry only its crossing.
    std::string reviewed = yaml;
    for (size_t pos = 0; (pos = reviewed.find("reason: \"\"", pos)) != std::string::npos; pos += 16)
        reviewed.replace(pos, 10, "reason: \"reviewed\"");
    WaiverManager waivers;
    REQUIRE(waivers.loadString(reviewed));
    CHECK(waivers.getWaivers().size() == 2);
    CHECK(waivers.isWaived("top.u_fifo.storage", "top.u_b.q1"));
    CHECK(waivers.isWaived("top.u_fifo.storage", "top.anything_else.q"));
    CHECK_FALSE(waivers.isWaived("top.u_other.q", "top.u_b.q1"));
    CHECK(waivers.isWaived("top.u_lone.q", "top.u_b.q6"));
    CHECK_FALSE(waivers.isWaived("top.u_lone.q", "top.u_b.q7"));
    fs::remove(path);
}

TEST_CASE("CDC ReportGenerator: waiver template folds a tight register-bank subtree",
          "[cdc][report][waiver][suggest][subtree]") {
    auto result = makeCdcResult();
    result.crossings.clear();
    auto* sysDom = result.clock_db.domains[0].get();
    auto* extDom = result.clock_db.domains[1].get();
    auto add = [&](ViolationCategory category, const std::string& source, const std::string& dest) {
        CrossingReport c;
        c.id = "X";
        c.category = category;
        c.source_signal = source;
        c.dest_signal = dest;
        c.source_domain = sysDom;
        c.dest_domain = extDom;
        c.rule = "Ac_cdc01";
        result.crossings.push_back(c);
    };
    // Register bank: 3 sibling sources under top.u_ip.u_reg, 8 open each.
    for (const char* reg : {"cfg0_q", "cfg1_q", "cfg2_q"})
        for (int i = 0; i < 8; ++i)
            add(ViolationCategory::Violation, std::string("top.u_ip.u_reg.") + reg, "top.u_b.q" + std::to_string(i));
    // A few non-open rows from the bank (within the purity bound).
    add(ViolationCategory::Info, "top.u_ip.u_reg.cfg0_q", "top.u_b.sync_q");
    // Same shape directly under a top-level IP: never a subtree suggestion.
    for (const char* reg : {"a_q", "b_q", "c_q"})
        for (int i = 0; i < 8; ++i)
            add(ViolationCategory::Violation, std::string("top.u_other.") + reg, "top.u_b.r" + std::to_string(i));
    // A subtree mostly waiving non-open rows is not suggested either.
    for (const char* reg : {"x_q", "y_q", "z_q"}) {
        for (int i = 0; i < 8; ++i)
            add(ViolationCategory::Violation, std::string("top.u_mixed.u_reg.") + reg, "top.u_b.s" + std::to_string(i));
        for (int i = 0; i < 8; ++i)
            add(ViolationCategory::Info, std::string("top.u_mixed.u_reg.") + reg, "top.u_b.t" + std::to_string(i));
    }

    auto path = fs::temp_directory_path() / ("svlens_waiver_subtree_" + std::to_string(::getpid()) + ".yaml");
    REQUIRE(ReportGenerator(result).generateWaiverTemplate(path, /*includeCautions=*/false));
    std::ifstream ifs(path);
    const std::string yaml((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    ifs.close();

    // 72 open findings: bank folds to 1 subtree entry, the other six
    // sources stay per-source groups.
    CHECK(yaml.find("72 open finding(s) in 7 entries") != std::string::npos);
    CHECK(yaml.find("1 of the grouped suggestion(s) fold a whole subtree") != std::string::npos);
    CHECK(yaml.find("SUGGESTED SUBTREE: 24 open finding(s) from 3 source(s) under this subtree") != std::string::npos);
    CHECK(yaml.find("crossing: \"top.u_ip.u_reg.* -> *\"") != std::string::npos);
    CHECK(yaml.find("Also waives 1 non-open crossing(s) from this subtree: 1 INFO") != std::string::npos);
    CHECK(yaml.find("WARNING: subtree entry") != std::string::npos);
    CHECK(yaml.find("top.u_other.*") == std::string::npos);
    CHECK(yaml.find("top.u_mixed.u_reg.*") == std::string::npos);
    CHECK(yaml.find("crossing: \"top.u_other.a_q -> *\"") != std::string::npos);

    // Reviewed, the subtree entry waives bank sources only, source-side:
    // a crossing into the bank from outside is not waived.
    std::string reviewed = yaml;
    for (size_t pos = 0; (pos = reviewed.find("reason: \"\"", pos)) != std::string::npos; pos += 16)
        reviewed.replace(pos, 10, "reason: \"reviewed\"");
    WaiverManager waivers;
    REQUIRE(waivers.loadString(reviewed));
    CHECK(waivers.isWaived("top.u_ip.u_reg.cfg9_q", "top.anything.q"));
    CHECK_FALSE(waivers.isWaived("top.u_outside.q", "top.u_ip.u_reg.cfg0_q"));
    fs::remove(path);
}

TEST_CASE("CDC ReportGenerator: root provenance is separate from crossing classification", "[cdc][report][lineage]") {
    auto result = makeCdcResult();
    auto* root = result.clock_db.sources[0].get();
    auto* derived = result.clock_db.sources[1].get();
    root->origin_signal = "top.clk_main_i";
    derived->origin_signal = "u_gate/clk_o";
    result.clock_db.root_by_path[root->origin_signal] = root;
    result.clock_db.root_by_path["top.gated_clk"] = root;
    auto gatedNet = std::make_unique<ClockNet>();
    gatedNet->hier_path = "top.gated_clk";
    gatedNet->source = derived;
    result.clock_db.addNet(std::move(gatedNet));

    auto path = fs::temp_directory_path() / "svlens_cdc_lineage_report.json";
    ReportGenerator(result).generateJSON(path);
    std::ifstream ifs(path);
    REQUIRE(ifs.good());
    std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    fs::remove(path);

    CHECK(content.find("\"source_root_domain\": \"sys_clk\"") != std::string::npos);
    CHECK(content.find("\"dest_root_domain\": \"sys_clk\"") != std::string::npos);
    CHECK(content.find("\"category\": \"VIOLATION\"") != std::string::npos);
}

TEST_CASE("CDC ReportGenerator: markdown output includes relationship and rationale details", "[cdc][report]") {
    auto result = makeCdcResult();
    ReportGenerator generator(result);

    auto path = fs::temp_directory_path() / "svlens_cdc_report_details.md";
    generator.generateMarkdown(path);

    std::ifstream ifs(path);
    REQUIRE(ifs.good());
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
    fs::remove(path);

    CHECK(content.find("Relationship: asynchronous") != std::string::npos);
    CHECK(content.find("Rationale: Async domains require a synchronizer") != std::string::npos);
    CHECK(content.find("Timing Basis: 8") != std::string::npos);
}


TEST_CASE("CDC ReportGenerator: intentional primitive sync types remain visible in json output", "[cdc][report]") {
    auto result = makeCdcResult();

    CrossingReport handshakeInfo;
    handshakeInfo.id = "INFO-INTENT-001";
    handshakeInfo.category = ViolationCategory::Info;
    handshakeInfo.severity = Severity::Info;
    handshakeInfo.source_signal = "top.u_hs.src_req_q";
    handshakeInfo.dest_signal = "top.u_hs.dst_req_q";
    handshakeInfo.source_domain = result.clock_db.domains[0].get();
    handshakeInfo.dest_domain = result.clock_db.domains[1].get();
    handshakeInfo.sync_type = SyncType::Handshake;
    handshakeInfo.relationship = "asynchronous";
    handshakeInfo.rationale = "Intentional handshake primitive";
    result.crossings.push_back(handshakeInfo);

    ReportGenerator generator(result);
    auto path = fs::temp_directory_path() / "svlens_cdc_report_intent.json";
    generator.generateJSON(path);

    std::ifstream ifs(path);
    REQUIRE(ifs.good());
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
    fs::remove(path);

    CHECK(content.find("INFO-INTENT-001") != std::string::npos);
    CHECK(content.find("\"sync_type\": \"handshake\"") != std::string::npos);
    CHECK(content.find("Intentional handshake primitive") != std::string::npos);
}

TEST_CASE("CDC ReportGenerator: SVA emitter prefixes underscore on leading-digit ids",
          "[cdc][report][sva][leading_digit]") {
    // Round 29 WARN #2: SystemVerilog identifiers cannot start with a
    // digit. svaSanitize replaces non-alnum with '_' but historically
    // would keep a leading digit, producing a property name like
    // `cdc_1_BAD_src_toggle` which wraps the digit safely -- BUT if a
    // crossing id sanitizes to a form that itself starts with a digit
    // (when used as a prefix elsewhere), the resulting identifier is
    // invalid. Lock the invariant that emitted property name (which
    // includes the sanitized id verbatim) starts with `cdc_` and the
    // sanitized id portion never independently begins with a digit.
    AnalysisResult result;
    auto sys = std::make_unique<ClockSource>();
    sys->name = "sys_clk";
    sys->type = ClockSource::Type::Primary;
    auto* sysPtr = result.clock_db.addSource(std::move(sys));
    auto* sysDom = result.clock_db.findOrCreateDomain(sysPtr, Edge::Posedge);
    auto ext = std::make_unique<ClockSource>();
    ext->name = "ext_clk";
    ext->type = ClockSource::Type::Primary;
    auto* extPtr = result.clock_db.addSource(std::move(ext));
    auto* extDom = result.clock_db.findOrCreateDomain(extPtr, Edge::Posedge);

    CrossingReport v;
    v.id = "1BAD"; // starts with a digit
    v.category = ViolationCategory::Violation;
    v.severity = Severity::High;
    v.source_signal = "top.q";
    v.dest_signal = "top.sync_q";
    v.source_domain = sysDom;
    v.dest_domain = extDom;
    v.sync_type = SyncType::None;
    result.crossings.push_back(std::move(v));
    addSvaSamplingFF(result, "top.sync_q", extDom);

    ReportGenerator gen(result);
    auto path = fs::temp_directory_path() / "svlens_sva_leading_digit.sva";
    REQUIRE(gen.generateSVA(path));

    std::ifstream ifs(path);
    REQUIRE(ifs.good());
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
    fs::remove(path);

    // Sanitized id portion must NOT begin with a digit. The full
    // property name is "cdc_<id_safe>_src_toggle"; the substring
    // immediately after "cdc_" must be an SV-identifier-safe prefix,
    // i.e. NOT a digit.
    auto pos = content.find("property cdc_");
    REQUIRE(pos != std::string::npos);
    char first_after_prefix = content[pos + std::string("property cdc_").size()];
    // SV identifiers cannot start with a digit; the sanitized id
    // portion must therefore not be in [0-9].
    bool is_digit = (first_after_prefix >= '0' && first_after_prefix <= '9');
    CHECK_FALSE(is_digit);
}

TEST_CASE("CDC ReportGenerator: SVA collision dedup avoids self-collision with literal _dup ids",
          "[cdc][report][sva][collision_self]") {
    // Round 32 ERROR-2 fix: the dedup logic synthesizes "_dup<n>" on
    // collisions, but if a *literal* crossing id already has the form
    // "X_dup2" (e.g. an upstream tool emitted that name), and a prior
    // "X" already collided once producing the same synthetic name, the
    // two distinct ids would still collapse to identical SVA property
    // declarations. Lock the invariant that EVERY emitted property
    // name appears exactly once across the whole file.
    AnalysisResult result;
    auto sys = std::make_unique<ClockSource>();
    sys->name = "sys_clk";
    sys->type = ClockSource::Type::Primary;
    auto* sysPtr = result.clock_db.addSource(std::move(sys));
    auto* sysDom = result.clock_db.findOrCreateDomain(sysPtr, Edge::Posedge);
    auto ext = std::make_unique<ClockSource>();
    ext->name = "ext_clk";
    ext->type = ClockSource::Type::Primary;
    auto* extPtr = result.clock_db.addSource(std::move(ext));
    auto* extDom = result.clock_db.findOrCreateDomain(extPtr, Edge::Posedge);

    auto mkViol = [&](const std::string& id) {
        CrossingReport v;
        v.id = id;
        v.category = ViolationCategory::Violation;
        v.severity = Severity::High;
        v.source_signal = "top.q";
        v.dest_signal = "top.sync_q";
        v.source_domain = sysDom;
        v.dest_domain = extDom;
        v.sync_type = SyncType::None;
        return v;
    };
    // First X collides with second X; would synthesize X_dup2 (the
    // post-increment value). Then a literal "X_dup2" comes through,
    // which would collide with the synthetic name without the guard.
    result.crossings.push_back(mkViol("X"));
    result.crossings.push_back(mkViol("X"));
    result.crossings.push_back(mkViol("X_dup2"));
    addSvaSamplingFF(result, "top.sync_q", extDom);

    ReportGenerator gen(result);
    auto path = fs::temp_directory_path() / "svlens_sva_collision_self.sva";
    REQUIRE(gen.generateSVA(path));
    std::ifstream ifs(path);
    REQUIRE(ifs.good());
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
    fs::remove(path);

    auto count_substr = [](const std::string& hay, const std::string& needle) {
        size_t n = 0, p = 0;
        while ((p = hay.find(needle, p)) != std::string::npos) {
            ++n; p += needle.size();
        }
        return n;
    };
    // Each emitted property declaration must be unique. Total
    // declarations equal the number of crossings (3, none dropped).
    CHECK(count_substr(content, "property cdc_") == 3);
    // The literal X_dup2 must have its own slot; if the synthetic
    // dedup collides with it, count would be 2 (both forms coalesced).
    // Expected: 1 occurrence of the bare X_dup2 name.
    CHECK(count_substr(content, "property cdc_X_dup2_src_toggle;") == 1);
}

TEST_CASE("CDC ReportGenerator: SVA emitter deduplicates colliding property names",
          "[cdc][report][sva][collision]") {
    // Round 29 WARN #2: two distinct crossing ids that collapse to the
    // same sanitized form (e.g. "VIOLATION-1" and "VIOLATION_1" both
    // sanitize to "VIOLATION_1") would produce duplicate property
    // declarations, which the SV parser rejects. Lock the invariant
    // that each emitted property name appears exactly once in the file.
    AnalysisResult result;
    auto sys = std::make_unique<ClockSource>();
    sys->name = "sys_clk";
    sys->type = ClockSource::Type::Primary;
    auto* sysPtr = result.clock_db.addSource(std::move(sys));
    auto* sysDom = result.clock_db.findOrCreateDomain(sysPtr, Edge::Posedge);
    auto ext = std::make_unique<ClockSource>();
    ext->name = "ext_clk";
    ext->type = ClockSource::Type::Primary;
    auto* extPtr = result.clock_db.addSource(std::move(ext));
    auto* extDom = result.clock_db.findOrCreateDomain(extPtr, Edge::Posedge);

    auto mkViol = [&](const std::string& id) {
        CrossingReport v;
        v.id = id;
        v.category = ViolationCategory::Violation;
        v.severity = Severity::High;
        v.source_signal = "top.q";
        v.dest_signal = "top.sync_q";
        v.source_domain = sysDom;
        v.dest_domain = extDom;
        v.sync_type = SyncType::None;
        return v;
    };
    result.crossings.push_back(mkViol("VIOLATION-1"));
    result.crossings.push_back(mkViol("VIOLATION_1"));
    addSvaSamplingFF(result, "top.sync_q", extDom);

    ReportGenerator gen(result);
    auto path = fs::temp_directory_path() / "svlens_sva_collision.sva";
    REQUIRE(gen.generateSVA(path));

    std::ifstream ifs(path);
    REQUIRE(ifs.good());
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
    fs::remove(path);

    // Count "property cdc_VIOLATION_1_src_toggle" occurrences. The
    // first crossing claims it; the second should disambiguate via an
    // ordinal suffix (e.g. _2 or similar) so the count of any single
    // exact name is at most 1.
    auto count_substr = [](const std::string& hay, const std::string& needle) {
        size_t n = 0, p = 0;
        while ((p = hay.find(needle, p)) != std::string::npos) {
            ++n; p += needle.size();
        }
        return n;
    };
    // Exactly one declaration of the bare name must appear; the
    // disambiguated form (whatever the implementation chooses) must
    // also be present so neither crossing is silently dropped.
    CHECK(count_substr(content, "property cdc_VIOLATION_1_src_toggle;") == 1);
    // The total number of `property cdc_` declarations should equal
    // the number of crossings (2) — none silently dropped.
    CHECK(count_substr(content, "property cdc_") == 2);
    // Round 33 WARN-2: pin the suffix-starts-at-2 contract so a
    // future change to the do-while index doesn't silently drift.
    CHECK(content.find("property cdc_VIOLATION_1_dup2_src_toggle;") !=
          std::string::npos);
}

TEST_CASE("CDC ReportGenerator: SVA emitter signals failure on unwritable path",
          "[cdc][report][sva][unwritable]") {
    // Round 29 WARN #3 fix: previously the SVA emitter opened an
    // ofstream and silently swallowed open-failure (e.g. parent
    // directory missing), returning void with no observable signal.
    // Locks the new contract: generateSVA returns false when the
    // output stream cannot be opened, true on success.
    auto result = makeCdcResult();
    ReportGenerator gen(result);

    // Force ofstream to fail by pointing at a parent directory that
    // does not exist. Use a path with random suffix to avoid stale
    // state from prior runs.
    auto bad_dir = fs::temp_directory_path() /
                   "svlens_sva_unwritable_DIR_THAT_DOES_NOT_EXIST_XYZ";
    auto bad_path = bad_dir / "out.sva";
    // Make sure the parent really doesn't exist before the call.
    fs::remove_all(bad_dir);

    bool ok = gen.generateSVA(bad_path);
    CHECK_FALSE(ok);
    CHECK_FALSE(fs::exists(bad_path));

    // Sanity: a writable path still returns true.
    auto good_path = fs::temp_directory_path() / "svlens_sva_writable.sva";
    fs::remove(good_path);
    bool ok2 = gen.generateSVA(good_path);
    CHECK(ok2);
    CHECK(fs::exists(good_path));
    fs::remove(good_path);
}

TEST_CASE("CDC ReportGenerator: SVA emitter on empty crossings emits header only",
          "[cdc][report][sva][empty]") {
    AnalysisResult result;  // no crossings
    ReportGenerator gen(result);
    auto path = fs::temp_directory_path() / "svlens_sva_empty.sva";
    REQUIRE(gen.generateSVA(path, "empty_top"));

    std::ifstream ifs(path);
    REQUIRE(ifs.good());
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
    fs::remove(path);

    CHECK(content.find("Crossings:  0") != std::string::npos);
    CHECK(content.find("empty_top") != std::string::npos);
    // No per-crossing header divider should appear.
    CHECK(content.find("Crossing  :") == std::string::npos);
    CHECK(content.find("property cdc_") == std::string::npos);
}

TEST_CASE("CDC ReportGenerator: SVA emitter never emits unsafe leading-dot expression",
          "[cdc][report][sva][leading_dot]") {
    // Round 28 TDD: code-reviewer flagged that a violation crossing
    // whose source_signal begins with '.' (e.g. ".q_a" produced when
    // the analyzer fails to prefix the hier-path) renders an invalid
    // SVA expression "!$stable(.q_a)". Lock the invariant that the
    // emitter never produces a leading-dot expression in $stable.
    AnalysisResult result;

    auto src = std::make_unique<ClockSource>();
    src->name = "src_clk";
    src->type = ClockSource::Type::Primary;
    auto* srcPtr = result.clock_db.addSource(std::move(src));
    auto* srcDom = result.clock_db.findOrCreateDomain(srcPtr, Edge::Posedge);

    auto dst = std::make_unique<ClockSource>();
    dst->name = "dst_clk";
    dst->type = ClockSource::Type::Primary;
    auto* dstPtr = result.clock_db.addSource(std::move(dst));
    auto* dstDom = result.clock_db.findOrCreateDomain(dstPtr, Edge::Posedge);

    CrossingReport bad;
    bad.id = "VIOLATION-Z";
    bad.category = ViolationCategory::Violation;
    bad.severity = Severity::High;
    bad.source_signal = ".q_leading_dot";  // truncated path
    bad.dest_signal = ".sync_q";
    bad.source_domain = srcDom;
    bad.dest_domain = dstDom;
    bad.sync_type = SyncType::None;
    result.crossings.push_back(std::move(bad));

    ReportGenerator gen(result);
    auto path = fs::temp_directory_path() / "svlens_sva_leading_dot.sva";
    REQUIRE(gen.generateSVA(path));

    std::ifstream ifs(path);
    REQUIRE(ifs.good());
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
    fs::remove(path);

    // INVARIANT: never emit a leading-dot expression inside $stable.
    CHECK(content.find("!$stable(.q_leading_dot)") == std::string::npos);
    CHECK(content.find(": cover property (") == std::string::npos);
    // INVARIANT: the unsanitized source path remains in the comment
    // header so a human can still trace the finding back.
    CHECK(content.find(".q_leading_dot") != std::string::npos);
}

TEST_CASE("CDC ReportGenerator: SVA emitter doc-only block for GrayCode sync",
          "[cdc][report][sva][gray]") {
    auto result = makeCdcResult();

    CrossingReport gray;
    gray.id = "INFO-GRAY";
    gray.category = ViolationCategory::Info;
    gray.severity = Severity::Info;
    gray.source_signal = "top.fifo.gray_ptr_q";
    gray.dest_signal = "top.fifo.synced_ptr";
    gray.source_domain = result.clock_db.domains[0].get();
    gray.dest_domain = result.clock_db.domains[1].get();
    gray.sync_type = SyncType::GrayCode;
    result.crossings.push_back(std::move(gray));

    ReportGenerator gen(result);
    auto path = fs::temp_directory_path() / "svlens_sva_gray.sva";
    REQUIRE(gen.generateSVA(path));

    std::ifstream ifs(path);
    REQUIRE(ifs.good());
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
    fs::remove(path);

    CHECK(content.find("INFO-GRAY") != std::string::npos);
    CHECK(content.find("Verified gray_code synchronizer") != std::string::npos);
    // Sanity: GrayCode is a verified sync, so no runtime cover.
    CHECK(content.find("property cdc_INFO_GRAY_src_toggle") ==
          std::string::npos);
}

TEST_CASE("CDC ReportGenerator: SVA emitter splits VIOLATION cover from INFO doc",
          "[cdc][report][sva]") {
    auto result = makeCdcResult();

    ReportGenerator generator(result);
    auto path = fs::temp_directory_path() / "svlens_cdc_report.sva";
    REQUIRE(generator.generateSVA(path, "top_module_under_test"));

    std::ifstream ifs(path);
    REQUIRE(ifs.good());
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
    fs::remove(path);

    // Header advertises top + crossing count.
    CHECK(content.find("svlens CDC analysis") != std::string::npos);
    CHECK(content.find("top_module_under_test") != std::string::npos);
    CHECK(content.find("Crossings:  2") != std::string::npos);

    // VIOLATION crossing emits a cover property using a sanitized id.
    CHECK(content.find("Crossing  : VIOLATION-001") != std::string::npos);
    CHECK(content.find("property cdc_VIOLATION_001_src_toggle") !=
          std::string::npos);
    CHECK(content.find("cover property (cdc_VIOLATION_001_src_toggle)") !=
          std::string::npos);
    // The property guards on the dest clock and asserts source toggle.
    CHECK(content.find("@(posedge top.u_b.clk_i) !$stable(top.u_a.q_data)") != std::string::npos);

    // Verified TwoFF synchronizer emits a doc-only block (no runtime
    // property to avoid bind-time signal-name fragility).
    CHECK(content.find("Crossing  : INFO-001") != std::string::npos);
    CHECK(content.find("Verified two_ff synchronizer") != std::string::npos);
    CHECK(content.find("property cdc_INFO_001_src_toggle") ==
          std::string::npos);
}

TEST_CASE("CDC ReportGenerator: linked 2FF and 3FF assertions use verified stages", "[cdc][report][sva][assert]") {
    auto result = makeCdcResult();
    auto* destDomain = result.clock_db.domains[1].get();

    auto addStage = [&](const std::string& path) {
        auto node = std::make_unique<FFNode>();
        node->hier_path = path;
        node->clock_path = path.substr(0, path.rfind('.')) + ".clk_i";
        node->declared_path = path;
        node->domain = destDomain;
        node->plain_capture = true; // the classifier's pure pass-through
        auto* ptr = node.get();
        result.ff_nodes.push_back(std::move(node));
        return ptr;
    };
    auto* first2 = addStage("top.sync2.q1");
    auto* second2 = addStage("top.sync2.q2");
    auto* first3 = addStage("top.sync3.q1");
    auto* second3 = addStage("top.sync3.q2");
    auto* third3 = addStage("top.sync3.q3");
    result.edges.push_back({first2, second2, {}, SyncType::None, false});
    result.edges.push_back({first3, second3, {}, SyncType::None, false});
    result.edges.push_back({second3, third3, {}, SyncType::None, false});

    for (auto [id, dest, type] : {std::tuple{"INFO-2", "top.sync2.q1", SyncType::TwoFF},
                                  std::tuple{"INFO-3", "top.sync3.q1", SyncType::ThreeFF}}) {
        CrossingReport crossing;
        crossing.id = id;
        crossing.category = ViolationCategory::Info;
        crossing.source_signal = "top.async_data";
        crossing.dest_signal = dest;
        crossing.source_domain = result.clock_db.domains[0].get();
        crossing.dest_domain = destDomain;
        crossing.sync_type = type;
        result.crossings.push_back(std::move(crossing));
    }

    ReportGenerator generator(result, true);
    auto svaPath = fs::temp_directory_path() / "svlens_sync_assertions.sva";
    REQUIRE(generator.generateSVA(svaPath));
    std::ifstream svaFile(svaPath);
    const std::string sva((std::istreambuf_iterator<char>(svaFile)), std::istreambuf_iterator<char>());
    fs::remove(svaPath);
    CHECK(sva.find("cdc_INFO_2_2ff: assert property") != std::string::npos);
    CHECK(sva.find("@(posedge top.sync2.clk_i)") != std::string::npos);
    CHECK(sva.find("top.sync2.q2 == $past(top.sync2.q1)") != std::string::npos);
    CHECK(sva.find("cdc_INFO_3_3ff: assert property") != std::string::npos);
    CHECK(sva.find("top.sync3.q3 == $past(top.sync3.q2)") != std::string::npos);

    destDomain->edge = Edge::Negedge;
    REQUIRE(generator.generateSVA(svaPath));
    std::ifstream fallingFile(svaPath);
    const std::string falling((std::istreambuf_iterator<char>(fallingFile)), std::istreambuf_iterator<char>());
    fs::remove(svaPath);
    CHECK(falling.find("@(negedge top.u_b.clk_i) !$stable(top.u_a.q_data)") != std::string::npos);
    CHECK(falling.find("@(negedge top.sync2.clk_i)") != std::string::npos);
    CHECK(falling.find("@(negedge top.sync3.clk_i)") != std::string::npos);
    destDomain->edge = Edge::Posedge;

    auto jsonPath = fs::temp_directory_path() / "svlens_sync_assertions.json";
    generator.generateJSON(jsonPath);
    std::ifstream jsonFile(jsonPath);
    const std::string json((std::istreambuf_iterator<char>(jsonFile)), std::istreambuf_iterator<char>());
    fs::remove(jsonPath);
    CHECK(json.find("\"sva_assertion_id\": \"cdc_INFO_2_2ff\"") != std::string::npos);
    CHECK(json.find("\"sva_assertion_id\": \"cdc_INFO_3_3ff\"") != std::string::npos);

    // An enabled flop is not a pure capture (FFNode::plain_capture).
    second2->capture_conditions.push_back("en_i");
    second2->plain_capture = false;
    const auto enabledPath = fs::temp_directory_path() / "svlens_sync_enabled_stage.sva";
    REQUIRE(generator.generateSVA(enabledPath));
    std::ifstream enabledFile(enabledPath);
    const std::string enabledSva((std::istreambuf_iterator<char>(enabledFile)), std::istreambuf_iterator<char>());
    fs::remove(enabledPath);
    CHECK(enabledSva.find("cdc_INFO_2_2ff: assert property") == std::string::npos);
    CHECK(enabledSva.find("cdc_INFO_3_3ff: assert property") != std::string::npos);
    second2->capture_conditions.clear();
    second2->plain_capture = true;

    auto reset = std::make_unique<ResetSignal>();
    reset->hier_path = "top.sync2.rst_ni";
    reset->declared_path = reset->hier_path;
    second2->reset = reset.get();
    result.clock_db.resets.push_back(std::move(reset));
    second2->capture_conditions.push_back("rst_ni");
    const auto resetOnlyPath = fs::temp_directory_path() / "svlens_sync_reset_guard.sva";
    REQUIRE(generator.generateSVA(resetOnlyPath));
    std::ifstream resetOnlyFile(resetOnlyPath);
    const std::string resetOnlySva((std::istreambuf_iterator<char>(resetOnlyFile)), std::istreambuf_iterator<char>());
    fs::remove(resetOnlyPath);
    CHECK(resetOnlySva.find("cdc_INFO_2_2ff: assert property") != std::string::npos);
    second2->capture_conditions.clear();
    second2->reset = nullptr;

    second2->width = 2;
    const auto unequalPath = fs::temp_directory_path() / "svlens_sync_unequal_stage.sva";
    REQUIRE(generator.generateSVA(unequalPath));
    std::ifstream unequalFile(unequalPath);
    const std::string unequalSva((std::istreambuf_iterator<char>(unequalFile)), std::istreambuf_iterator<char>());
    fs::remove(unequalPath);
    CHECK(unequalSva.find("cdc_INFO_2_2ff: assert property") == std::string::npos);
    second2->width = 1;

    third3->capture_conditions.push_back("en_i");
    third3->plain_capture = false;
    const auto thirdEnabledPath = fs::temp_directory_path() / "svlens_sync_enabled_third_stage.sva";
    REQUIRE(generator.generateSVA(thirdEnabledPath));
    std::ifstream thirdEnabledFile(thirdEnabledPath);
    const std::string thirdEnabledSva((std::istreambuf_iterator<char>(thirdEnabledFile)),
                                      std::istreambuf_iterator<char>());
    fs::remove(thirdEnabledPath);
    CHECK(thirdEnabledSva.find("cdc_INFO_2_2ff: assert property") != std::string::npos);
    // The enabled third stage ends the assertion; the first two stages still
    // transfer every clock, so they keep their check. The id keeps the
    // chain's three stages (it was cdc_INFO_3_2ff, contradicting three_ff)
    // and the comment says which stages are checked.
    CHECK(thirdEnabledSva.find("cdc_INFO_3_3ff: assert property") != std::string::npos);
    CHECK(thirdEnabledSva.find("_2ff: assert property (p_cdc_INFO_3") == std::string::npos);
    CHECK(thirdEnabledSva.find("// Checks stages 1-2 of this 3-stage chain: stage 3 cannot be stated") !=
          std::string::npos);
    CHECK(thirdEnabledSva.find("top.sync3.q2 == $past(top.sync3.q1)") != std::string::npos);
    CHECK(thirdEnabledSva.find("top.sync3.q3 == $past") == std::string::npos);
    third3->capture_conditions.clear();
    third3->plain_capture = true;

    first2->declared_path.clear();
    const auto skippedPath = fs::temp_directory_path() / "svlens_sync_opaque_stage.sva";
    REQUIRE(generator.generateSVA(skippedPath));
    std::ifstream skippedFile(skippedPath);
    const std::string skipped((std::istreambuf_iterator<char>(skippedFile)), std::istreambuf_iterator<char>());
    fs::remove(skippedPath);
    CHECK(skipped.find("cdc_INFO_2_2ff: assert property") == std::string::npos);
    CHECK(skipped.find("cdc_INFO_3_3ff: assert property") != std::string::npos);
}

TEST_CASE("CDC ReportGenerator: an n_ff assertion covers the chain up to its first enabled stage",
          "[cdc][report][sva][assert]") {
    // A sync -> pipeline -> enabled-register chain counts 4 stages (n_ff).
    // Requiring every counted stage to be guard-free dropped the assertion
    // that three_ff used to give its first three stages.
    auto result = makeCdcResult();
    auto* destDomain = result.clock_db.domains[1].get();
    std::vector<FFNode*> stages;
    for (const char* leaf : {"s1", "s2", "p1", "p2"}) {
        auto node = std::make_unique<FFNode>();
        node->hier_path = std::string("top.en4.") + leaf;
        node->clock_path = "top.en4.clk_b";
        node->declared_path = node->hier_path;
        node->domain = destDomain;
        node->plain_capture = true;
        stages.push_back(node.get());
        result.ff_nodes.push_back(std::move(node));
    }
    for (size_t i = 1; i < stages.size(); ++i)
        result.edges.push_back({stages[i - 1], stages[i], {}, SyncType::None, false});
    CrossingReport crossing;
    crossing.id = "INFO-1";
    crossing.category = ViolationCategory::Info;
    crossing.source_signal = "top.en4.a_q";
    crossing.dest_signal = "top.en4.s1";
    crossing.source_domain = result.clock_db.domains[0].get();
    crossing.dest_domain = destDomain;
    crossing.sync_type = SyncType::NFF;
    crossing.sync_stages = 4;
    result.crossings.push_back(std::move(crossing));

    ReportGenerator generator(result, true);
    auto emit = [&](const char* name) {
        const auto path = fs::temp_directory_path() / name;
        REQUIRE(generator.generateSVA(path));
        std::ifstream file(path);
        std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        fs::remove(path);
        return text;
    };

    stages[3]->capture_conditions.push_back("en");
    stages[3]->plain_capture = false;
    const auto guarded = emit("svlens_nff_enabled_tail.sva");
    // The id names the chain's 4 stages (sync_stages); it was cdc_INFO_1_3ff,
    // which a consumer reading the suffix took for a 3-stage chain.
    CHECK(guarded.find("cdc_INFO_1_4ff: assert property") != std::string::npos);
    CHECK(guarded.find("cdc_INFO_1_3ff") == std::string::npos);
    CHECK(guarded.find("// Checks stages 1-3 of this 4-stage chain: stage 4 cannot be stated as a plain transfer") !=
          std::string::npos);
    CHECK(guarded.find("top.en4.s2 == $past(top.en4.s1) && top.en4.p1 == $past(top.en4.s2)") != std::string::npos);
    CHECK(guarded.find("top.en4.p2 == $past") == std::string::npos);
    CHECK(guarded.find("Verified n_ff synchronizer; no safe generic assertion") == std::string::npos);
    CHECK(guarded.find("//       N is the chain's sync_stages.") != std::string::npos);

    stages[3]->capture_conditions.clear();
    stages[3]->plain_capture = true;
    const auto plain = emit("svlens_nff_plain.sva");
    CHECK(plain.find("cdc_INFO_1_4ff: assert property") != std::string::npos);
    CHECK(plain.find("top.en4.p2 == $past(top.en4.p1)") != std::string::npos);
    CHECK(plain.find("// Checks stages") == std::string::npos);

    // Fewer than two plain stages is no assertion at all.
    stages[1]->capture_conditions.push_back("en");
    stages[1]->plain_capture = false;
    const auto none = emit("svlens_nff_enabled_second.sva");
    CHECK(none.find("cdc_INFO_1_") == std::string::npos);
    CHECK(none.find("Verified n_ff synchronizer; no safe generic assertion") != std::string::npos);
}

TEST_CASE("CDC ReportGenerator: stages under a synchronous reset are checked on edges where it is inactive",
          "[cdc][report][sva][assert]") {
    // A stage guarded by anything but its asynchronous reset ended the
    // assertion, so a chain in one synchronous-reset block got none. Its
    // copy conditions (FFNode::copy_conditions) are now the antecedent, and
    // a stage that is not a pure capture still ends it.
    auto result = makeCdcResult();
    auto* destDomain = result.clock_db.domains[1].get();
    std::vector<FFNode*> stages;
    for (const char* leaf : {"s1", "s2", "s3"}) {
        auto node = std::make_unique<FFNode>();
        node->hier_path = std::string("top.sr.") + leaf;
        node->clock_path = "top.sr.clk_b";
        node->declared_path = node->hier_path;
        node->domain = destDomain;
        node->plain_capture = true;
        stages.push_back(node.get());
        result.ff_nodes.push_back(std::move(node));
    }
    for (size_t i = 1; i < stages.size(); ++i)
        result.edges.push_back({stages[i - 1], stages[i], {}, SyncType::None, false});
    CrossingReport crossing;
    crossing.id = "INFO-1";
    crossing.category = ViolationCategory::Info;
    crossing.source_signal = "top.sr.a_q";
    crossing.dest_signal = "top.sr.s1";
    crossing.source_domain = result.clock_db.domains[0].get();
    crossing.dest_domain = destDomain;
    crossing.sync_type = SyncType::ThreeFF;
    crossing.sync_stages = 3;
    result.crossings.push_back(std::move(crossing));

    ReportGenerator generator(result, true);
    auto emit = [&](const char* name) {
        const auto path = fs::temp_directory_path() / name;
        REQUIRE(generator.generateSVA(path));
        std::ifstream file(path);
        std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        fs::remove(path);
        CHECK(slang::syntax::SyntaxTree::fromText(text)->diagnostics().empty());
        return text;
    };
    const std::string transfers = "(top.sr.s2 == $past(top.sr.s1) && top.sr.s3 == $past(top.sr.s2));";

    // A shared synchronous reset: one antecedent for both stages.
    const std::vector<std::vector<SignalLevel>> srstLow{{SignalLevel{"top.sr.srst", false}}};
    stages[1]->copy_conditions = srstLow;
    stages[2]->copy_conditions = srstLow;
    const auto shared = emit("svlens_srst_shared.sva");
    CHECK(shared.find("cdc_INFO_1_3ff: assert property") != std::string::npos);
    CHECK(shared.find("!top.sr.srst |=> " + transfers) != std::string::npos);
    CHECK(shared.find("// Checks stages") == std::string::npos);

    // Different levels per stage, alternatives, and the asynchronous reset
    // left to disable iff.
    auto reset = std::make_unique<ResetSignal>();
    reset->hier_path = "top.sr.rst_n";
    reset->declared_path = reset->hier_path;
    reset->is_async = true;
    stages[2]->reset = reset.get();
    result.clock_db.resets.push_back(std::move(reset));
    stages[2]->copy_conditions = {{SignalLevel{"top.sr.clr", false}, SignalLevel{"top.sr.go", true}},
                                  {SignalLevel{"top.sr.load", true}}};
    const auto mixed = emit("svlens_srst_mixed.sva");
    CHECK(mixed.find("disable iff (!top.sr.rst_n)") != std::string::npos);
    CHECK(mixed.find("!top.sr.srst && ((!top.sr.clr && top.sr.go) || (top.sr.load)) |=> " + transfers) !=
          std::string::npos);

    // An alternative on an unsafe path is left out; with none left the
    // stage cannot be stated and the assertion stops before it.
    stages[2]->copy_conditions = {{SignalLevel{"top.sr.a+b", true}}, {SignalLevel{"top.sr.load", true}}};
    const auto narrowed = emit("svlens_srst_narrowed.sva");
    CHECK(narrowed.find("!top.sr.srst && top.sr.load |=> " + transfers) != std::string::npos);
    stages[2]->copy_conditions.clear();
    const auto unstated = emit("svlens_srst_unstated.sva");
    CHECK(unstated.find("// Checks stages 1-2 of this 3-stage chain: stage 3 cannot be stated") != std::string::npos);
    CHECK(unstated.find("!top.sr.srst |=> (top.sr.s2 == $past(top.sr.s1));") != std::string::npos);

    // A stage that is not a pure capture (a later write overrides part of
    // the copy) gets no transfer claim, even as a chain's second stage.
    stages[2]->copy_conditions = {{}};
    stages[1]->plain_capture = false;
    const auto overridden = emit("svlens_srst_overridden.sva");
    CHECK(overridden.find("cdc_INFO_1_") == std::string::npos);
    CHECK(overridden.find("top.sr.s2 == $past") == std::string::npos);
    CHECK(overridden.find("Verified three_ff synchronizer; no safe generic assertion") != std::string::npos);
}

TEST_CASE("CDC ReportGenerator: verified prim_fifo_async pointer gets a linked Gray assertion",
          "[cdc][report][sva][fifo]") {
    auto result = makeCdcResult();
    auto reset = std::make_unique<ResetSignal>();
    reset->hier_path = "top.fifo.rst_wr_ni";
    reset->is_async = true;
    reset->polarity = ResetSignal::Polarity::ActiveLow;
    auto* resetPtr = reset.get();
    result.clock_db.resets.push_back(std::move(reset));
    auto pointer = std::make_unique<FFNode>();
    pointer->hier_path = "top.fifo.fifo_wptr_gray_q";
    pointer->domain = result.clock_db.domains[0].get();
    pointer->reset = resetPtr;
    pointer->width = 3;
    pointer->primitive_name = "prim_fifo_async";
    auto* pointerPtr = pointer.get();
    result.ff_nodes.push_back(std::move(pointer));

    CrossingReport crossing;
    crossing.id = "CAUTION-FIFO";
    crossing.category = ViolationCategory::Caution;
    crossing.source_signal = pointerPtr->hier_path;
    crossing.dest_signal = "top.fifo.sync_wptr.q1";
    crossing.source_domain = pointerPtr->domain;
    crossing.dest_domain = result.clock_db.domains[1].get();
    crossing.sync_type = SyncType::AsyncFIFO;
    result.crossings.push_back(crossing);

    ReportGenerator generator(result, true);
    const auto svaPath = fs::temp_directory_path() / "svlens_fifo_gray_assertion.sva";
    REQUIRE(generator.generateSVA(svaPath));
    std::ifstream svaFile(svaPath);
    const std::string sva((std::istreambuf_iterator<char>(svaFile)), std::istreambuf_iterator<char>());
    fs::remove(svaPath);
    CHECK(sva.find("cdc_CAUTION_FIFO_fifo_gray: assert property") != std::string::npos);
    CHECK(sva.find("$countones(top.fifo.fifo_wptr_gray_q ^ $past(top.fifo.fifo_wptr_gray_q)) <= 1") !=
          std::string::npos);
    CHECK(sva.find("disable iff ((!top.fifo.rst_wr_ni) !== '0)") != std::string::npos);
    CHECK(sva.find("@(posedge top.fifo.clk_wr_i)") != std::string::npos);
    CHECK(slang::syntax::SyntaxTree::fromText(sva)->diagnostics().empty());

    const auto jsonPath = fs::temp_directory_path() / "svlens_fifo_gray_assertion.json";
    generator.generateJSON(jsonPath);
    std::ifstream jsonFile(jsonPath);
    const std::string json((std::istreambuf_iterator<char>(jsonFile)), std::istreambuf_iterator<char>());
    fs::remove(jsonPath);
    CHECK(json.find("\"sva_assertion_id\": \"cdc_CAUTION_FIFO_fifo_gray\"") != std::string::npos);

    const auto skippedPath = fs::temp_directory_path() / "svlens_fifo_gray_skipped.sva";
    auto emitsFifoGray = [&]() {
        CHECK(generator.generateSVA(skippedPath));
        std::ifstream skippedFile(skippedPath);
        const std::string skipped((std::istreambuf_iterator<char>(skippedFile)), std::istreambuf_iterator<char>());
        fs::remove(skippedPath);
        return skipped.find("cdc_CAUTION_FIFO_fifo_gray: assert property") != std::string::npos;
    };
    pointerPtr->primitive_name = "unverified_fifo";
    CHECK_FALSE(emitsFifoGray());
    pointerPtr->primitive_name = "prim_fifo_async";
    pointerPtr->width = 1;
    CHECK_FALSE(emitsFifoGray());
    pointerPtr->width = 3;
    resetPtr->is_async = false;
    CHECK_FALSE(emitsFifoGray());
    resetPtr->is_async = true;
    resetPtr->polarity = ResetSignal::Polarity::ActiveHigh;
    CHECK_FALSE(emitsFifoGray());
    resetPtr->polarity = ResetSignal::Polarity::ActiveLow;
    result.crossings.back().dest_signal = "top.other.q1";
    CHECK_FALSE(emitsFifoGray());
    result.crossings.back().dest_signal = "top.fifo.sync_wptr.q1";
    result.crossings.back().category = ViolationCategory::Violation;
    CHECK_FALSE(emitsFifoGray());
    result.crossings.back().category = ViolationCategory::Caution;
    result.crossings.back().sync_type = SyncType::None;
    CHECK_FALSE(emitsFifoGray());
    result.crossings.back().sync_type = SyncType::AsyncFIFO;
    pointerPtr->hier_path = "top.fifo.fifo_rptr_gray_q";
    resetPtr->hier_path = "top.fifo.rst_rd_ni";
    result.crossings.back().source_signal = pointerPtr->hier_path;
    result.crossings.back().dest_signal = "top.fifo.sync_rptr.q1";
    CHECK(emitsFifoGray());

    result.crossings.back().dest_signal = "top.other.q1";
    generator.generateJSON(jsonPath);
    std::ifstream skippedJsonFile(jsonPath);
    const std::string skippedJson((std::istreambuf_iterator<char>(skippedJsonFile)), std::istreambuf_iterator<char>());
    fs::remove(jsonPath);
    CHECK(skippedJson.find("cdc_CAUTION_FIFO_fifo_gray") == std::string::npos);
}

TEST_CASE("CDC ReportGenerator: FIFO Gray and 2FF stage assertions both link to one crossing",
          "[cdc][report][sva][fifo][assert]") {
    auto result = makeCdcResult();
    auto reset = std::make_unique<ResetSignal>();
    reset->hier_path = "top.fifo.rst_wr_ni";
    reset->is_async = true;
    auto* resetPtr = reset.get();
    result.clock_db.resets.push_back(std::move(reset));
    auto source = std::make_unique<FFNode>();
    source->hier_path = "top.fifo.fifo_wptr_gray_q";
    source->domain = result.clock_db.domains[0].get();
    source->reset = resetPtr;
    source->primitive_name = "prim_fifo_async";
    source->width = 4;
    result.ff_nodes.push_back(std::move(source));
    auto first = std::make_unique<FFNode>();
    first->hier_path = "top.fifo.sync_wptr.q1";
    first->clock_path = "top.fifo.sync_wptr.clk_i";
    first->declared_path = first->hier_path;
    first->domain = result.clock_db.domains[1].get();
    auto* firstPtr = first.get();
    result.ff_nodes.push_back(std::move(first));
    auto second = std::make_unique<FFNode>();
    second->hier_path = "top.fifo.sync_wptr.q2";
    second->declared_path = second->hier_path;
    second->domain = firstPtr->domain;
    second->plain_capture = true;
    auto* secondPtr = second.get();
    result.ff_nodes.push_back(std::move(second));
    result.edges.push_back({firstPtr, secondPtr, {}, SyncType::None, false});

    CrossingReport crossing;
    crossing.id = "INFO-FIFO";
    crossing.category = ViolationCategory::Info;
    crossing.source_signal = "top.fifo.fifo_wptr_gray_q";
    crossing.dest_signal = firstPtr->hier_path;
    crossing.source_domain = result.clock_db.domains[0].get();
    crossing.dest_domain = firstPtr->domain;
    crossing.sync_type = SyncType::TwoFF;
    result.crossings.push_back(crossing);

    ReportGenerator generator(result, true);
    const auto svaPath = fs::temp_directory_path() / "svlens_fifo_two_assertions.sva";
    REQUIRE(generator.generateSVA(svaPath));
    std::ifstream svaFile(svaPath);
    const std::string sva((std::istreambuf_iterator<char>(svaFile)), std::istreambuf_iterator<char>());
    fs::remove(svaPath);
    CHECK(sva.find("cdc_INFO_FIFO_2ff: assert property") != std::string::npos);
    CHECK(sva.find("cdc_INFO_FIFO_fifo_gray: assert property") != std::string::npos);
    CHECK(slang::syntax::SyntaxTree::fromText(sva)->diagnostics().empty());

    const auto jsonPath = fs::temp_directory_path() / "svlens_fifo_two_assertions.json";
    generator.generateJSON(jsonPath);
    std::ifstream jsonFile(jsonPath);
    const std::string json((std::istreambuf_iterator<char>(jsonFile)), std::istreambuf_iterator<char>());
    fs::remove(jsonPath);
    CHECK(json.find("\"sva_assertion_id\": \"cdc_INFO_FIFO_2ff\"") != std::string::npos);
    CHECK(json.find("\"sva_assertion_ids\": [\"cdc_INFO_FIFO_2ff\", \"cdc_INFO_FIFO_fifo_gray\"]") !=
          std::string::npos);
}

TEST_CASE("CDC ReportGenerator: verified prim_sync_reqack emits ACK-needs-REQ assertion",
          "[cdc][report][sva][handshake]") {
    auto result = makeCdcResult();
    auto sourceReset = std::make_unique<ResetSignal>();
    sourceReset->hier_path = "top.u_reqack.rst_src_ni";
    sourceReset->is_async = true;
    auto* sourceResetPtr = sourceReset.get();
    result.clock_db.resets.push_back(std::move(sourceReset));
    auto destReset = std::make_unique<ResetSignal>();
    destReset->hier_path = "top.u_reqack.req_sync.u_sync_1.rst_ni";
    destReset->is_async = true;
    auto* destResetPtr = destReset.get();
    result.clock_db.resets.push_back(std::move(destReset));
    auto source = std::make_unique<FFNode>();
    source->hier_path = "top.u_reqack.src_req_q";
    source->domain = result.clock_db.domains[0].get();
    source->reset = sourceResetPtr;
    source->primitive_name = "prim_sync_reqack";
    auto* sourcePtr = source.get();
    result.ff_nodes.push_back(std::move(source));
    auto dest = std::make_unique<FFNode>();
    dest->hier_path = "top.u_reqack.req_sync.u_sync_1.q_o";
    dest->domain = result.clock_db.domains[1].get();
    dest->reset = destResetPtr;
    auto* destPtr = dest.get();
    result.ff_nodes.push_back(std::move(dest));
    result.clock_db.directed_aliases["top.u_reqack.rst_dst_ni"] = {"top.u_reqack.req_sync.rst_ni"};
    result.clock_db.directed_aliases["top.u_reqack.req_sync.rst_ni"] = {destResetPtr->hier_path};

    CrossingReport crossing;
    crossing.id = "INFO-HANDSHAKE";
    crossing.category = ViolationCategory::Info;
    crossing.source_signal = sourcePtr->hier_path;
    crossing.dest_signal = destPtr->hier_path;
    crossing.source_domain = sourcePtr->domain;
    crossing.dest_domain = destPtr->domain;
    crossing.sync_type = SyncType::Handshake;
    result.crossings.push_back(crossing);

    ReportGenerator generator(result, true);
    const auto svaPath = fs::temp_directory_path() / "svlens_reqack_assertion.sva";
    REQUIRE(generator.generateSVA(svaPath));
    std::ifstream svaFile(svaPath);
    const std::string sva((std::istreambuf_iterator<char>(svaFile)), std::istreambuf_iterator<char>());
    fs::remove(svaPath);
    CHECK(sva.find("cdc_INFO_HANDSHAKE_ack_requires_req: assert property") != std::string::npos);
    CHECK(sva.find("top.u_reqack.dst_ack_i |-> top.u_reqack.dst_req_o") != std::string::npos);
    CHECK(sva.find("disable iff ((!top.u_reqack.rst_dst_ni) !== '0)") != std::string::npos);
    CHECK(sva.find("@(posedge top.u_reqack.clk_dst_i)") != std::string::npos);
    CHECK(slang::syntax::SyntaxTree::fromText(sva)->diagnostics().empty());

    const auto jsonPath = fs::temp_directory_path() / "svlens_reqack_assertion.json";
    generator.generateJSON(jsonPath);
    std::ifstream jsonFile(jsonPath);
    const std::string json((std::istreambuf_iterator<char>(jsonFile)), std::istreambuf_iterator<char>());
    fs::remove(jsonPath);
    CHECK(json.find("\"sva_assertion_id\": \"cdc_INFO_HANDSHAKE_ack_requires_req\"") != std::string::npos);

    const auto skippedPath = fs::temp_directory_path() / "svlens_reqack_skipped.sva";
    auto emitsReqAck = [&]() {
        CHECK(generator.generateSVA(skippedPath));
        std::ifstream skippedFile(skippedPath);
        const std::string skipped((std::istreambuf_iterator<char>(skippedFile)), std::istreambuf_iterator<char>());
        fs::remove(skippedPath);
        return skipped.find("cdc_INFO_HANDSHAKE_ack_requires_req: assert property") != std::string::npos;
    };
    sourcePtr->primitive_name = "unverified_reqack";
    CHECK_FALSE(emitsReqAck());
    sourcePtr->primitive_name = "prim_sync_reqack";
    sourcePtr->width = 2;
    CHECK_FALSE(emitsReqAck());
    sourcePtr->width = 1;
    sourceResetPtr->is_async = false;
    CHECK_FALSE(emitsReqAck());
    sourceResetPtr->is_async = true;
    destResetPtr->is_async = false;
    CHECK_FALSE(emitsReqAck());
    destResetPtr->is_async = true;
    result.crossings.back().category = ViolationCategory::Violation;
    CHECK_FALSE(emitsReqAck());
    result.crossings.back().category = ViolationCategory::Info;
    sourcePtr->hier_path = "top.u_reqack.dst_ack_q";
    result.crossings.back().source_signal = sourcePtr->hier_path;
    CHECK_FALSE(emitsReqAck());
    sourcePtr->hier_path = "top.u_reqack.src_req_q";
    result.crossings.back().source_signal = sourcePtr->hier_path;
    destPtr->hier_path = "top.u_reqack.other.q_o";
    result.crossings.back().dest_signal = destPtr->hier_path;
    CHECK_FALSE(emitsReqAck());
    destPtr->hier_path = "top.u_reqack.req_sync.u_sync_1.q_o";
    result.crossings.back().dest_signal = destPtr->hier_path;
    result.clock_db.directed_aliases.clear();
    CHECK_FALSE(emitsReqAck());
    generator.generateJSON(jsonPath);
    std::ifstream skippedJsonFile(jsonPath);
    const std::string skippedJson((std::istreambuf_iterator<char>(skippedJsonFile)), std::istreambuf_iterator<char>());
    fs::remove(jsonPath);
    CHECK(skippedJson.find("cdc_INFO_HANDSHAKE_ack_requires_req") == std::string::npos);
}

TEST_CASE("CDC ReportGenerator: HTML embeds navigable crossing data safely", "[cdc][report][html]") {
    auto result = makeCdcResult();
    result.crossings[0].recommendation = "review </script> path";
    ReportGenerator generator(result);
    auto path = fs::temp_directory_path() / "svlens_cdc_report.html";
    generator.generateHTML(path);

    std::ifstream file(path);
    REQUIRE(file.good());
    const std::string html((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    fs::remove(path);

    CHECK(html.find("id=\"crossing-list\"") != std::string::npos);
    CHECK(html.find("id=\"module-filter\"") != std::string::npos);
    CHECK(html.find("VIOLATION-001") != std::string::npos);
    CHECK(html.find("review <\\/script> path") != std::string::npos);
    CHECK(html.find("review </script> path") == std::string::npos);
}

TEST_CASE("CDC ReportGenerator: HTML embeds the FF network with distinct driver identities", "[cdc][report][html]") {
    auto result = makeCdcResult();
    result.ff_nodes.clear();
    auto ff = [&](std::string path, ClockDomain* domain) {
        auto& node = result.ff_nodes.emplace_back(std::make_unique<FFNode>());
        node->hier_path = path;
        node->domain = domain;
        return node.get();
    };
    auto* src = ff("soc.s", result.clock_db.domains[0].get());
    auto* other = ff("soc.s", result.clock_db.domains[1].get());
    auto* dst = ff("soc.d", nullptr);
    src->clock_path = "soc.clk";
    src->width = 3;
    ResetSignal reset;
    reset.hier_path = "rst</script><!--<script>{{TOP_MODULE}}";
    reset.is_async = true;
    src->reset = &reset;
    result.edges.emplace_back().source = src; // dangling destination must not become a link
    auto& edge = result.edges.emplace_back();
    edge.source = other;
    edge.dest = dst;
    edge.control_only = edge.mux_select = edge.has_comb_logic = edge.reconvergent = true;
    result.edges.push_back({dst, src});

    ReportGenerator generator(result);
    const auto path = fs::temp_directory_path() / "svlens_cdc_network.html";
    REQUIRE(generator.generateHTML(path, "{{JSON_DATA}}"));
    const auto html = readHoldReport(path);
    const auto start = html.find(R"(<script id="network-data" type="application/json">)");
    REQUIRE(start != std::string::npos);
    const auto network = html.substr(start, html.find("</script>", start) - start);
    CHECK(network.find(R"("name":"soc.s","width":3,"domain":"sys_clk","edge":"posedge")") != std::string::npos);
    CHECK(network.find(R"("clock":"soc.clk")") != std::string::npos);
    CHECK(network.find(R"("reset_async":true,"reset_polarity":"active_low")") != std::string::npos);
    CHECK(network.find(R"("name":"soc.d","width":1})") != std::string::npos);
    CHECK(network.find(R"("edges":[[1,2,15],[2,0,0]])") != std::string::npos);
    CHECK(network.find("<!--") == std::string::npos);
    CHECK(network.find("{{TOP_MODULE}}") != std::string::npos);
    CHECK(html.find("{{JSON_DATA}}") != std::string::npos);
    CHECK(html.find("{{NETWORK_DATA}}") == std::string::npos);
}

TEST_CASE("CDC ReportGenerator: reset usage groups FF sinks by reset path", "[cdc][report][reset]") {
    auto result = makeCdcResult();
    auto reset = std::make_unique<ResetSignal>();
    reset->hier_path = "top.rst_n";
    reset->is_async = true;
    reset->driver_ff_path = "top.reset_q";
    reset->source_domain = "sys_clk";
    reset->driver_inverted = true;
    auto* resetPtr = reset.get();
    result.clock_db.resets.push_back(std::move(reset));
    for (size_t domain = 0; domain < 2; ++domain) {
        auto ff = std::make_unique<FFNode>();
        ff->hier_path = "top.q" + std::to_string(domain);
        ff->domain = result.clock_db.domains[domain].get();
        ff->reset = resetPtr;
        result.ff_nodes.push_back(std::move(ff));
    }
    ReportGenerator generator(result);
    auto path = fs::temp_directory_path() / "svlens_reset_usage.json";
    generator.generateJSON(path);
    std::ifstream file(path);
    const std::string json((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    fs::remove(path);
    CHECK(json.find("\"reset_usage\": [") != std::string::npos);
    CHECK(json.find("\"signal\": \"top.rst_n\"") != std::string::npos);
    CHECK(json.find("\"ff_count\": 2") != std::string::npos);
    CHECK(json.find("\"driver_ff\": \"top.reset_q\"") != std::string::npos);
    CHECK(json.find("\"driver_inverted\": true") != std::string::npos);
    CHECK(json.find("\"source_domain\": \"sys_clk\"") != std::string::npos);
    CHECK(json.find("\"dest_domains\": [\"ext_clk\", \"sys_clk\"]") != std::string::npos);
}

TEST_CASE("CDC ReportGenerator: conflicting mux-branch FF polarity stays ambiguous", "[cdc][report][reset][mux]") {
    auto result = makeCdcResult();
    auto reset = std::make_unique<ResetSignal>();
    reset->hier_path = "top.rst_n";
    reset->is_async = true;
    auto* resetPtr = reset.get();
    result.clock_db.resets.push_back(std::move(reset));

    auto source = std::make_unique<FFNode>();
    source->hier_path = "top.reset_q";
    source->domain = result.clock_db.domains[0].get();
    result.ff_nodes.push_back(std::move(source));
    auto sink = std::make_unique<FFNode>();
    sink->hier_path = "top.sink_q";
    sink->domain = result.clock_db.domains[1].get();
    sink->reset = resetPtr;
    result.ff_nodes.push_back(std::move(sink));

    result.clock_db.directed_aliases["top.reset_q"] = {"top.u_mux.clk0_i"};
    result.clock_db.reset_inversions["top.reset_q"] = {"top.u_mux.clk0_i"};
    result.clock_db.directed_aliases["top.u_mux.clk_o"] = {"top.rst_n"};
    result.clock_db.reset_mux_inputs["top.u_mux.clk_o"] =
        ResetMuxInputs{"top.u_mux.clk0_i", "top.u_mux.clk1_i", "top.u_mux.sel_i"};

    const auto path = fs::temp_directory_path() / ("svlens_reset_mux_polarity_" + std::to_string(::getpid()) + ".json");
    ReportGenerator(result).generateJSON(path);
    std::ifstream file(path);
    REQUIRE(file.good());
    const std::string json((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    fs::remove(path);
    const auto signalPos = json.find("\"signal\": \"top.rst_n\"");
    REQUIRE(signalPos != std::string::npos);
    const auto lineEnd = json.find('\n', signalPos);
    const auto record = json.substr(signalPos, lineEnd - signalPos);
    CHECK(record.find("\"input0_candidate_ffs\": [{\"path\": \"top.reset_q\", \"domain\": \"sys_clk\", "
                      "\"inversion_ambiguous\": true}]") != std::string::npos);
    CHECK(record.find("\"inverted\"") == std::string::npos);
    CHECK(record.find("\"driver_ff\"") == std::string::npos);
}

TEST_CASE("CDC ReportGenerator: mixed reset provenance is not published as unique", "[cdc][report][reset]") {
    auto result = makeCdcResult();
    for (size_t i = 0; i < 2; ++i) {
        auto reset = std::make_unique<ResetSignal>();
        reset->hier_path = "top.rst_n";
        reset->is_async = true;
        if (i == 0) {
            reset->driver_ff_path = "top.reset_q";
            reset->source_domain = "sys_clk";
        }
        auto ff = std::make_unique<FFNode>();
        ff->hier_path = "top.q" + std::to_string(i);
        ff->domain = result.clock_db.domains[i].get();
        ff->reset = reset.get();
        result.clock_db.resets.push_back(std::move(reset));
        result.ff_nodes.push_back(std::move(ff));
    }
    const auto path = fs::temp_directory_path() / "svlens_reset_mixed_provenance.json";
    ReportGenerator(result).generateJSON(path);
    std::ifstream file(path);
    const std::string json((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    fs::remove(path);
    CHECK(json.find("\"ff_count\": 2") != std::string::npos);
    CHECK(json.find("\"driver_ff\"") == std::string::npos);
}

TEST_CASE("CDC ReportGenerator: conflicting reset inversion parity omits driver provenance", "[cdc][report][reset]") {
    auto result = makeCdcResult();
    for (size_t i = 0; i < 2; ++i) {
        auto reset = std::make_unique<ResetSignal>();
        reset->hier_path = "top.rst_n";
        reset->is_async = true;
        reset->driver_ff_path = "top.reset_q";
        reset->source_domain = "sys_clk";
        reset->driver_inverted = i == 0;
        auto ff = std::make_unique<FFNode>();
        ff->hier_path = "top.q" + std::to_string(i);
        ff->domain = result.clock_db.domains[i].get();
        ff->reset = reset.get();
        result.clock_db.resets.push_back(std::move(reset));
        result.ff_nodes.push_back(std::move(ff));
    }
    const auto path = fs::temp_directory_path() / "svlens_reset_mixed_inversion.json";
    ReportGenerator(result).generateJSON(path);
    std::ifstream file(path);
    const std::string json((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    fs::remove(path);
    CHECK(json.find("\"ff_count\": 2") != std::string::npos);
    CHECK(json.find("\"driver_ff\"") == std::string::npos);
    CHECK(json.find("\"driver_inverted\"") == std::string::npos);
}

TEST_CASE("CDC ReportGenerator: SVA lookup rejects ambiguous stages on every generation", "[cdc][report][sva]") {
    auto result = makeCdcResult();
    auto* dest = result.crossings[1].dest_domain;
    auto stage = [&](const std::string& name) {
        addSvaSamplingFF(result, name, dest);
        auto* ff = result.ff_nodes.back().get();
        ff->plain_capture = true;
        return ff;
    };
    auto* first = stage(result.crossings[1].dest_signal);
    auto* second = stage("top.u_b.sync2");
    auto connect = [&](FFNode* to) {
        auto& edge = result.edges.emplace_back();
        edge.source = first;
        edge.dest = to;
    };
    connect(second);
    connect(second);
    ReportGenerator generator(result, true);
    const auto path = fs::temp_directory_path() / ("svlens_repeat_" + std::to_string(getpid()));
    auto check = [&](bool present) {
        REQUIRE(generator.generateJSON(path));
        std::ifstream json(path);
        const std::string text((std::istreambuf_iterator<char>(json)), {});
        fs::remove(path);
        CHECK((text.find("cdc_INFO_001_2ff") != std::string::npos) == present);
        REQUIRE(generator.generateSVA(path));
        std::ifstream sva(path);
        const std::string code((std::istreambuf_iterator<char>(sva)), {});
        fs::remove(path);
        CHECK((code.find("cdc_INFO_001_2ff: assert property") != std::string::npos) == present);
    };
    check(true);
    connect(stage("top.u_b.other"));
    check(false);
    result.edges.back().has_comb_logic = true;
    check(true);
    stage(first->hier_path);
    check(false);
}
