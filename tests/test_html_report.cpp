#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include "HtmlReport.h"
#include "ConnRunnerUtils.h"
#include "JsonReport.h"
#include "TestUtils.h"
#include <yaml-cpp/yaml.h>
#include "AnalysisEngine.h"
#include <sstream>

using namespace connect;
using namespace Catch::Matchers;
using slang::ast::ArgumentDirection;

static ReportData makeHtmlTestData() {
    ReportData data;
    data.topModule = "soc_top";

    PortInfo src;
    src.instancePath = "soc_top.u_cpu"; src.portName = "o_data";
    src.direction = ArgumentDirection::Out; src.width = 32; src.isSigned = false;

    PortInfo dst;
    dst.instancePath = "soc_top.u_bus"; dst.portName = "i_data";
    dst.direction = ArgumentDirection::In; dst.width = 16; dst.isSigned = false;

    Connection conn{src, dst};
    data.graph.connections.push_back(conn);

    Issue issue;
    issue.type = Issue::Type::WIDTH_MISMATCH;
    issue.severity = Issue::Severity::ERROR;
    issue.port = src;
    issue.connection = conn;
    issue.detail = "Truncation: 32 bits -> 16 bits";
    data.active.push_back(issue);

    return data;
}

TEST_CASE("HtmlReport: produces valid HTML document") {
    auto data = makeHtmlTestData();
    std::ostringstream out;
    HtmlReportGenerator gen;
    gen.generate(data, out);
    auto html = out.str();

    CHECK_THAT(html, ContainsSubstring("<!DOCTYPE html>"));
    CHECK_THAT(html, ContainsSubstring("</html>"));
}

TEST_CASE("HtmlReport: embeds JSON data with module and issues") {
    auto data = makeHtmlTestData();
    std::ostringstream out;
    HtmlReportGenerator gen;
    gen.generate(data, out);
    auto html = out.str();

    CHECK_THAT(html, ContainsSubstring("\"top\":"));
    CHECK_THAT(html, ContainsSubstring("soc_top"));
    CHECK_THAT(html, ContainsSubstring("WIDTH_MISMATCH"));
}

TEST_CASE("HtmlReport: is self-contained and has no external CDN references") {
    auto data = makeHtmlTestData();
    std::ostringstream out;
    HtmlReportGenerator gen;
    gen.generate(data, out);
    auto html = out.str();

    CHECK_THAT(html, ContainsSubstring("window.vis"));
    CHECK_THAT(html, !ContainsSubstring("https://"));
    CHECK_THAT(html, !ContainsSubstring("unpkg.com"));
}

TEST_CASE("HtmlReport: empty graph produces valid HTML") {
    ReportData data;
    data.topModule = "empty_top";
    std::ostringstream out;
    HtmlReportGenerator gen;
    gen.generate(data, out);
    auto html = out.str();

    CHECK_THAT(html, ContainsSubstring("<!DOCTYPE html>"));
    CHECK_THAT(html, ContainsSubstring("</html>"));
    CHECK_THAT(html, ContainsSubstring("empty_top"));
}

TEST_CASE("HtmlReport: analysis data is embedded when present") {
    auto data = makeHtmlTestData();

    // Run the AnalysisEngine to populate the analysis field
    AnalysisEngine analysisEngine;
    data.analysis = analysisEngine.analyze(data);

    std::ostringstream out;
    HtmlReportGenerator gen;
    gen.generate(data, out);
    auto html = out.str();

    // The JSON should contain analysis data
    CHECK_THAT(html, ContainsSubstring("overall_score"));
    CHECK_THAT(html, ContainsSubstring("module_health"));
}

TEST_CASE("HtmlReport: no unreplaced placeholders") {
    auto data = makeHtmlTestData();
    std::ostringstream out;
    HtmlReportGenerator gen;
    gen.generate(data, out);
    auto html = out.str();

    // All {{...}} placeholders should have been replaced
    CHECK(html.find("{{") == std::string::npos);
}

TEST_CASE("HtmlReport: special characters in module name are escaped") {
    ReportData data;
    data.topModule = "mod<>&\"test";
    std::ostringstream out;
    HtmlReportGenerator gen;
    gen.generate(data, out);
    auto html = out.str();

    CHECK_THAT(html, ContainsSubstring("<!DOCTYPE html>"));
    CHECK_THAT(html, ContainsSubstring("</html>"));

    // The HTML-escaped module name should appear in the title/header
    // Raw < > & " should NOT appear unescaped in the TOP_MODULE placeholder spots
    CHECK_THAT(html, ContainsSubstring("&lt;"));
    CHECK_THAT(html, ContainsSubstring("&gt;"));
    CHECK_THAT(html, ContainsSubstring("&amp;"));
    CHECK_THAT(html, ContainsSubstring("&quot;"));
}

TEST_CASE("HtmlReport: contains severity color styling") {
    auto data = makeHtmlTestData();
    std::ostringstream out;
    HtmlReportGenerator gen;
    gen.generate(data, out);
    auto html = out.str();

    // Dark theme background
    CHECK_THAT(html, ContainsSubstring("#1a1a2e"));
    // Severity colors for issue sidebar
    CHECK_THAT(html, ContainsSubstring("ERROR"));
}

namespace {
YAML::Node htmlNetwork(const ReportData& data) {
    std::ostringstream out;
    HtmlReportGenerator{}.generate(data, out);
    const auto html = out.str();
    constexpr std::string_view marker = R"(<script id="network-data" type="application/json">)";
    const auto start = html.find(marker);
    REQUIRE(start != std::string::npos);
    const auto pos = start + marker.size();
    const auto end = html.find("</script>", pos);
    REQUIRE(end != std::string::npos);
    std::ostringstream json;
    JsonReportGenerator{}.generate(data, json);
    CHECK(html.find(json.str()) != std::string::npos);
    return YAML::Load(html.substr(pos, end - pos));
}

YAML::Node findEdge(const YAML::Node& net, const std::string& source, const std::string& dest) {
    for (const auto& edge : net["edges"])
        if (edge["source"].as<std::string>() == source && edge["dest"].as<std::string>() == dest)
            return edge;
    return YAML::Node(YAML::NodeType::Undefined);
}
} // namespace

TEST_CASE("HtmlReport: known forwarding and sequential dependencies are distinct from peer wiring") {
    auto rtl = testutils::compileFile("sv/trace_port_deps.sv");
    REQUIRE(rtl);
    ConnCliOptions opts;
    opts.topModule = "trace_port_deps";
    ReportData data;
    data.topModule = opts.topModule;
    data.sourceManager = rtl.compilation->getSourceManager();
    for (const auto* format : {"html", "all"}) {
        CAPTURE(format);
        opts.format = format;
        REQUIRE(buildConnectionGraph(*rtl.compilation, opts, data.graph));
        const auto net = htmlNetwork(data);
        REQUIRE(net["nodes"].IsSequence());
        REQUIRE(net["edges"].IsSequence());
        const auto edge = [&](const std::string& a, const std::string& b) {
            return findEdge(net, "trace_port_deps." + a, "trace_port_deps." + b);
        };
        CHECK(edge("u_src.o_a", "a")["kind"].as<std::string>() == "binding");
        CHECK(edge("a", "u_mid.i_a")["kind"].as<std::string>() == "binding");
        CHECK(edge("u_mid.i_a", "u_mid.o_b1")["kind"].as<std::string>() == "copy");
        CHECK_FALSE(edge("u_mid.i_a", "u_mid.o_b2"));
        CHECK(edge("u_reg.i_a", "u_reg.o_b1")["kind"].as<std::string>() == "dependency");
        CHECK_FALSE(edge("u_reg.i_b", "u_reg.o_b1"));
        CHECK_FALSE(edge("u_prim.i_a", "u_prim.o_a"));
        CHECK(edge("u_wmid.i_a", "u_wmid.u_mid.i_a")["kind"].as<std::string>() == "binding");
        CHECK(edge("u_wmid.u_mid.o_b1", "u_wmid.o_1")["kind"].as<std::string>() == "binding");
        bool sawPin = false;
        for (const auto& node : net["nodes"]) {
            if (node["name"].as<std::string>() != "trace_port_deps.u_mid.i_a")
                continue;
            sawPin = true;
            CHECK(node["direction"].as<std::string>() == "input");
            CHECK(node["width"].as<int>() == 1);
            CHECK(node["line"].as<int>() < node["binding"]["line"].as<int>());
            CHECK(node["column"].as<int>() > 0);
        }
        CHECK(sawPin);
    }
    opts.format = "json";
    REQUIRE(buildConnectionGraph(*rtl.compilation, opts, data.graph));
    CHECK(data.graph.portDependencies.empty());
    CHECK(data.graph.pathBindings.empty());
}

TEST_CASE("HtmlReport: selected copies preserve the input offset and symbol data stays inert") {
    ReportData data;
    const std::string unit = R"(top.{{JSON_DATA}}</script>)";
    data.topModule = "top";
    data.graph.allPorts = {testutils::makePort(unit, "i", ArgumentDirection::In, 8),
                           testutils::makePort(unit, "q", ArgumentDirection::Out, 4)};
    auto& deps = data.graph.portDependencies[unit];
    deps.inputBit["i"] = 1;
    deps.outputs["q"] = {2};
    deps.copies["q"] = {"i", {4, 7}};
    const auto net = htmlNetwork(data);
    const auto copy = findEdge(net, unit + ".i", unit + ".q");
    REQUIRE(copy);
    CHECK(copy["source_bits"]["low"].as<int>() == 4);
    CHECK(copy["source_bits"]["high"].as<int>() == 7);
    CHECK(copy["dest_bits"]["low"].as<int>() == 0);
    CHECK(copy["dest_bits"]["high"].as<int>() == 3);
}

TEST_CASE("HtmlReport: one neighbour per dependency with distinct ordinal mappings counted once") {
    ReportData data;
    data.graph.allPorts = {testutils::makePort("top.u", "i", ArgumentDirection::In, 2),
                           testutils::makePort("top.u", "o", ArgumentDirection::Out, 2)};
    auto& deps = data.graph.portDependencies["top.u"];
    deps.inputBit["i"] = 1;
    deps.outputs["o"] = {2};
    deps.routes["o"] = {{1, {1, 1}, {0, 0}}, {1, {1, 1}, {1, 1}}, {1, {1, 1}, {0, 0}}};
    const auto net = htmlNetwork(data);
    REQUIRE(net["edges"].size() == 1);
    const auto edge = findEdge(net, "top.u.i", "top.u.o");
    CHECK(edge["kind"].as<std::string>() == "dependency");
    CHECK(edge["route_count"].as<int>() == 2);
    CHECK(edge["source_bits"]["low"].as<int>() == 1);
    CHECK_FALSE(edge["dest_bits"]);
    CHECK_FALSE(net["truncated"].as<bool>());
}
