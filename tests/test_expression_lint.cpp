#include <catch2/catch_test_macros.hpp>

#include "TestHelpersCdc.h"
#include "lint/LintRules.h"

#include <map>
#include <string>

namespace {

std::map<std::string, int> exprRules(const std::string& sv, const std::string& top = "top") {
    auto compiled = testutils::cdc::compileInlineSV(sv, "expr_lint");
    REQUIRE(compiled);
    std::map<std::string, int> rules;
    for (const auto& issue : connect::collectExpressionLintIssues(*compiled.compilation, top))
        ++rules[issue.ruleId];
    return rules;
}

int count(const std::map<std::string, int>& rules, const std::string& rule) {
    auto it = rules.find("svlens:" + rule);
    return it == rules.end() ? 0 : it->second;
}

} // namespace

TEST_CASE("ExpressionLint: constant conditions and case selectors", "[lint][expression]") {
    auto bad = exprRules(R"(
module top(input logic a, b, input logic [3:0] x, output logic y, output logic [3:0] z);
  localparam logic [1:0] MODE = 2'd1;
  always_comb begin
    if (1'b1) y = a; else y = b;
    case (MODE)
      2'd0: z = x;
      2'd1: z = ~x;
      default: z = '0;
    endcase
  end
endmodule)");
    CHECK(count(bad, "constant-condition") == 1);
    CHECK(count(bad, "constant-case-selector") == 1);

    // Parameter-driven conditions and the reverse-case idiom are intentional.
    auto good = exprRules(R"(
module top #(parameter bit En = 1'b1) (input logic a, b, input logic [1:0] s, output logic y);
  always_comb begin
    if (En) y = a; else y = b;
    case (1'b1)
      s[0]: y = a;
      s[1]: y = b;
      default: ;
    endcase
  end
endmodule)");
    CHECK(count(good, "constant-condition") == 0);
    CHECK(count(good, "constant-case-selector") == 0);
    CHECK(count(good, "non-constant-case-label") == 0);
}

TEST_CASE("ExpressionLint: non-constant case labels", "[lint][expression]") {
    auto bad = exprRules(R"(
module top(input logic [1:0] s, k0, input logic a, output logic y);
  always_comb case (s) k0: y = a; default: y = 1'b0; endcase
endmodule)");
    CHECK(count(bad, "non-constant-case-label") == 1);
    auto good = exprRules(R"(
module top(input logic [1:0] s, input logic a, output logic y);
  always_comb case (s) inside [2'd0:2'd1]: y = a; default: y = 1'b0; endcase
endmodule)");
    CHECK(count(good, "non-constant-case-label") == 0);
}

TEST_CASE("ExpressionLint: X data, X/Z extension and undersized literals", "[lint][expression]") {
    auto bad = exprRules(R"(
module top(input logic sel, a, input logic [3:0] v, output logic y, output logic [7:0] p, q, output logic c);
  assign y = sel ? a : 1'bx;
  assign p = 8'bx1;
  assign q = 8'bz1;
  assign c = (v == 4'b101);
endmodule)");
    CHECK(count(bad, "x-assignment") == 2);
    CHECK(count(bad, "literal-x-extended") == 1);
    CHECK(count(bad, "literal-z-extended") == 1);
    CHECK(count(bad, "undersized-binary-literal") == 1);

    auto good = exprRules(R"(
module top(input logic sel, a, input logic [3:0] v, output logic y, output logic [7:0] p, output logic c, d);
  assign y = sel ? a : 1'b0;
  assign p = 8'b0;
  assign c = (v == 4'b0101);
  assign d = (v === 4'bxxxx);
endmodule)");
    CHECK(count(good, "x-assignment") == 0);
    CHECK(count(good, "undersized-binary-literal") == 0);
}

TEST_CASE("ExpressionLint: literal zero extension", "[lint][expression]") {
    CHECK(count(exprRules("module top(output logic [7:0] y); assign y = 4'b1010; endmodule"),
                "literal-zero-extended") == 1);
    auto good = exprRules(R"(
module top(output logic [7:0] y, z, w);
  assign y = 8'b0000_1010;
  assign z = '0;
  assign w = 4'd0;
endmodule)");
    CHECK(count(good, "literal-zero-extended") == 0);
}

TEST_CASE("ExpressionLint: index width and range", "[lint][expression]") {
    auto bad = exprRules(R"(
module top(input logic clk, input logic [1:0] n, input logic [2:0] idx, s, input logic [7:0] v, d,
           output logic y, z, output logic [7:0] q, output logic [3:0] r);
  logic [3:0] k;
  logic [7:0] mem [0:5];
  assign k = 4'd9;
  assign y = v[n];
  assign z = v[k];
  always_ff @(posedge clk) mem[idx] <= d;
  assign q = mem[idx];
  assign r = v[s*2 +: 4];
endmodule)");
    CHECK(count(bad, "index-too-narrow") == 1);
    CHECK(count(bad, "index-out-of-range") == 3);
    CHECK(count(bad, "part-select-out-of-range") == 1);

    // Full-width, guarded, sliced, and internally driven indices are fine.
    auto good = exprRules(R"(
module top(input logic [2:0] idx, input logic [3:0] cnt, input logic s, input logic [7:0] v, d,
           output logic y, w, output logic [7:0] q, output logic [3:0] r);
  logic [7:0] mem [0:5];
  logic [2:0] ptr;
  assign y = v[idx];
  assign w = v[cnt[1:0]];
  assign q = (idx < 6) ? mem[idx] : '0;
  assign r = v[s*4 +: 4];
  always_comb ptr = idx;
endmodule)");
    CHECK(count(good, "index-too-narrow") == 0);
    CHECK(count(good, "index-out-of-range") == 0);
    CHECK(count(good, "part-select-out-of-range") == 0);
}

TEST_CASE("ExpressionLint: shifts and carry loss", "[lint][expression]") {
    auto bad = exprRules(R"(
module top(input logic [7:0] a, b, output logic [7:0] y, z, s);
  assign y = a << 2;
  assign z = a >> 8;
  assign s = a + b;
endmodule)");
    CHECK(count(bad, "shift-overflow") == 1);
    CHECK(count(bad, "shift-amount-overflow") == 1);
    CHECK(count(bad, "carry-loss") == 1);

    auto good = exprRules(R"(
module top(input logic clk, input logic [7:0] a, b, input logic c, output logic [9:0] y,
           output logic [7:0] z, n, output logic [8:0] s);
  logic [7:0] cnt;
  assign y = {2'b0, a} << 2;
  assign z = a >> 7;
  assign s = a + b;
  assign n = a + (c ? 1 : 2);
  always_ff @(posedge clk) cnt <= cnt + b;
endmodule)");
    CHECK(count(good, "shift-overflow") == 0);
    CHECK(count(good, "shift-amount-overflow") == 0);
    CHECK(count(good, "carry-loss") == 0);
}

TEST_CASE("ExpressionLint: comparisons", "[lint][expression]") {
    auto bad = exprRules(R"(
module top(input logic [7:0] a, input logic [3:0] b, input logic [1:0] c, output logic eq, gt, ge);
  assign eq = (a == b);
  assign gt = (c > 2'd3);
  assign ge = (b >= 4'd0);
endmodule)");
    CHECK(count(bad, "compare-width-mismatch") == 1);
    CHECK(count(bad, "constant-comparison") == 2);

    auto good = exprRules(R"(
module top #(parameter int unsigned Min = 0) (input logic [7:0] a, input logic [3:0] b,
           input logic [1:0] c, output logic eq, gt, ge, pm);
  assign eq = (a == {4'b0, b});
  assign gt = (c > 2'd2);
  assign ge = (b >= 4'd1);
  assign pm = (b >= Min);
endmodule)");
    CHECK(count(good, "compare-width-mismatch") == 0);
    CHECK(count(good, "constant-comparison") == 0);
}

TEST_CASE("ExpressionLint: bitwise conditions and nested ternaries", "[lint][expression]") {
    auto bad = exprRules(R"(
module top(input logic [3:0] va, vb, input logic s0, s1, a, b, c, d, output logic y, z);
  always_comb if (va & vb) y = d; else y = 1'b0;
  assign z = s0 ? s1 ? a : b : c;
endmodule)");
    CHECK(count(bad, "bitwise-in-condition") == 1);
    CHECK(count(bad, "nested-ternary-parentheses") == 1);

    auto good = exprRules(R"(
module top(input logic [3:0] va, vb, input logic s0, s1, a, b, c, d, output logic y, z, w);
  always_comb if (s0 & s1) y = d; else y = 1'b0;
  assign z = s0 ? (s1 ? a : b) : c;
  assign w = s0 ? a : s1 ? b : c;
endmodule)");
    CHECK(count(good, "bitwise-in-condition") == 0);
    CHECK(count(good, "nested-ternary-parentheses") == 0);
}

TEST_CASE("ExpressionLint: parameter typing and X values", "[lint][expression]") {
    auto bad = exprRules(R"(
module sub #(parameter W = 4, parameter logic [3:0] INIT = 4'b10x1) (input logic clk, output logic [3:0] q);
  localparam MASK = 4'hF;
  always_ff @(posedge clk) q <= INIT & MASK;
endmodule
module top(input logic clk, output logic [3:0] q);
  sub #(.W(4)) u_sub(.clk(clk), .q(q));
endmodule)");
    CHECK(count(bad, "untyped-parameter") == 2);
    CHECK(count(bad, "parameter-x-value") == 1);

    auto good = exprRules(R"(
module sub #(parameter int unsigned W = 4, parameter bit [3:0] INIT = 4'b1001,
             parameter MemInitFile = "") (input logic clk, output logic [3:0] q);
  localparam logic [3:0] MASK = 4'hF;
  always_ff @(posedge clk) q <= INIT & MASK;
endmodule
module top(input logic clk, output logic [3:0] q);
  sub u_sub(.clk(clk), .q(q));
endmodule)");
    CHECK(count(good, "untyped-parameter") == 0);
    CHECK(count(good, "parameter-x-value") == 0);
}

TEST_CASE("ExpressionLint: statically dead branches are skipped", "[lint][expression][negative]") {
    auto rules = exprRules(R"(
module top #(parameter int W = 8) (input logic [7:0] a, output logic [7:0] y);
  always_comb begin
    if (W > 16) y = a >> 20;
    else        y = a;
  end
endmodule)");
    CHECK(count(rules, "shift-amount-overflow") == 0);
}
