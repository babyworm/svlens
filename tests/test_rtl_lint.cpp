#include <catch2/catch_test_macros.hpp>

#include "LintCollector.h"
#include "RtlLint.h"
#include "TestHelpersCdc.h"

#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <unistd.h>

namespace {

std::map<std::string, int> rtlRules(const std::string& sv, const std::string& top) {
    auto compiled = testutils::cdc::compileInlineSV(sv, "rtl_lint");
    REQUIRE(compiled);
    std::map<std::string, int> rules;
    for (const auto& issue : connect::collectRtlLintIssues(*compiled.compilation, top))
        ++rules[issue.ruleId];
    return rules;
}

std::map<std::string, int> slangRules(const std::string& sv, const std::string& top) {
    static int counter = 0;
    const auto path = std::filesystem::temp_directory_path() /
                      ("slang_lint_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".sv");
    std::ofstream(path) << sv;
    std::map<std::string, int> rules;
    for (const auto& issue : connect::collectSlangLintIssues({"svlens", path.string()}, top)) {
        ++rules[issue.ruleId];
        CHECK(issue.lineNumber > 0);
        CHECK(issue.file.find("slang_lint_") != std::string::npos);
    }
    std::filesystem::remove(path);
    return rules;
}

} // namespace

TEST_CASE("RtlLint: combinational loop across hierarchy is reported", "[lint][comb-loop]") {
    auto rules = rtlRules(R"(
module inv(input logic a, output logic y); assign y = ~a; endmodule
module loop_top(input logic en, output logic o);
  logic a, b;
  inv u_inv(.a(b), .y(a));
  assign b = a & en;
  assign o = b;
endmodule)",
                          "loop_top");
    CHECK(rules.count("svlens:comb-loop") == 1);
}

TEST_CASE("RtlLint: bit-disjoint chains, loop counters, and dead branches are not loops",
          "[lint][comb-loop][negative]") {
    auto rules = rtlRules(R"(
package fp_pkg;
  typedef struct packed { logic valid; logic [3:0] data; logic ready; } bus_t;
  function automatic logic [3:0] payload(bus_t b);
    logic unused;
    unused = ^b;
    return b.data;
  endfunction
endpackage
module fp_top #(parameter bit Alt = 1'b1) (input logic [7:0] a, input logic [3:0] d, output logic [7:0] s,
                                          output logic [3:0] q);
  logic [8:0] c;
  assign c[0] = 1'b0;
  for (genvar i = 0; i < 8; i++) begin : g_add
    assign s[i] = a[i] ^ c[i];
    assign c[i+1] = a[i] & c[i];
  end
  logic [7:0] acc;
  always_comb begin
    acc = '0;
    for (int k = 0; k < 8; k = k + 1) acc |= {7'b0, s[k]};
  end
  fp_pkg::bus_t bus;
  logic rdy;
  logic [3:0] w [2];
  // ready depends on data only: the pattern maps fields positionally and the
  // function summary ignores its `unused = ^b` lint sink.
  assign bus = '{valid: d[0], data: d, ready: rdy};
  assign rdy = fp_pkg::payload(bus) == 4'h0;
  for (genvar t = 0; t < 2; t++) begin : g_w
    always_comb begin
      if (Alt) w[t] = d;
      else w[t] = w[1-t];
    end
  end
  assign q = w[0] ^ w[1] ^ acc[3:0];
endmodule)",
                          "fp_top");
    CHECK(rules.count("svlens:comb-loop") == 0);
    CHECK(rules.count("svlens:multi-driven") == 0);
}

TEST_CASE("RtlLint: procedural assignment kinds and incomplete case", "[lint][procedural]") {
    auto rules = rtlRules(R"(
module proc_top(input logic clk, input logic [1:0] sel, input logic [3:0] d, output logic [3:0] q, r, t);
  always_ff @(posedge clk) q = d;
  always_comb r <= d;
  always_comb begin
    t = '0;
    case (sel)
      2'd0: t = d;
      2'd1: t = ~d;
    endcase
  end
endmodule)",
                          "proc_top");
    CHECK(rules["svlens:blocking-in-ff"] == 1);
    CHECK(rules["svlens:nonblocking-in-comb"] == 1);
    CHECK(rules["svlens:case-incomplete"] == 1);

    const auto clean = rtlRules(R"(
module proc_ok(input logic clk, input logic [1:0] sel, input logic [3:0] d, output logic [3:0] q, t);
  always_ff @(posedge clk) begin
    automatic logic [3:0] tmp = d;
    q <= tmp;
  end
  always_comb begin
    case (sel)
      2'd0: t = d;
      2'd1: t = ~d;
      2'd2, 2'd3: t = '0;
    endcase
  end
endmodule)",
                                "proc_ok");
    CHECK(clean.empty());
}

TEST_CASE("RtlLint: multiple drivers on a wire, tri-state excluded", "[lint][multi-driven]") {
    auto rules = rtlRules(R"(
module src(output logic [3:0] o); assign o = 4'h3; endmodule
module md_top(input logic [3:0] d, input logic oe, output wire [3:0] y, output wire [3:0] bus);
  src u_src(.o(y));
  assign y = d;
  assign bus = oe ? d : 4'bz;
  assign bus = oe ? 4'bz : ~d;
endmodule)",
                          "md_top");
    CHECK(rules["svlens:multi-driven"] == 1);
}

TEST_CASE("SlangLint: slang semantic and analysis warnings become LINT issues", "[lint][slang]") {
    auto rules = slangRules(R"(
module sl_top(input logic en, input logic [7:0] d, output logic [3:0] q, output logic [7:0] l);
  assign q = d;
  always_comb if (en) l = d;
endmodule)",
                            "sl_top");
    CHECK(rules.count("slang:width-trunc") == 1);
    CHECK(rules.count("slang:inferred-latch") == 1);
}
