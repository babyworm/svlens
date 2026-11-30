#include <catch2/catch_test_macros.hpp>

#include "TestHelpersCdc.h"
#include "lint/LintRules.h"

#include <filesystem>
#include <fstream>
#include <map>
#include <string>

namespace {

std::map<std::string, int> styleRules(const std::string& sv, const std::string& top = "top") {
    auto compiled = testutils::cdc::compileInlineSV(sv, "style_lint");
    REQUIRE(compiled);
    std::map<std::string, int> rules;
    for (const auto& issue : connect::collectStyleLintIssues(*compiled.compilation, top))
        ++rules[issue.ruleId];
    return rules;
}

} // namespace

TEST_CASE("StyleLint: legacy always blocks are reported", "[lint][style][legacy-always]") {
    auto rules = styleRules(R"(
module top(input logic clk, a, b, output logic y, q, l);
  always @* y = a & b;
  always @(posedge clk) q <= a;
  always @(a or b) l = a | b;
endmodule)");
    CHECK(rules["svlens:legacy-always"] == 3);
}

TEST_CASE("StyleLint: always_comb/always_ff and testbench always are clean", "[lint][style][legacy-always][negative]") {
    auto rules = styleRules(R"(
module top(input logic clk, a, b, output logic y, q);
  logic c;
  always_comb y = a & b;
  always_ff @(posedge clk) q <= a;
  always #5 c = ~c;
  always @(posedge clk) begin #1 c = a; end
endmodule)");
    CHECK(rules.count("svlens:legacy-always") == 0);
}

TEST_CASE("StyleLint: implicitly static subroutines with storage are reported",
          "[lint][style][implicit-static-subroutine]") {
    auto rules = styleRules(R"(
package p;
  function logic [3:0] f(input logic [3:0] v); logic [3:0] t; t = v + 1; return t; endfunction
endpackage
module top(input logic [3:0] a, output logic [3:0] y, z);
  task inc(input logic [3:0] v, output logic [3:0] r); r = v + 1; endtask
  always_comb inc(a, y);
  assign z = p::f(a);
endmodule)");
    CHECK(rules["svlens:implicit-static-subroutine"] == 2);
}

TEST_CASE("StyleLint: automatic, explicit static, local-free, and class subroutines are clean",
          "[lint][style][implicit-static-subroutine][negative]") {
    auto rules = styleRules(R"(
package p;
  class c; function int m(); int t; t = 1; return t; endfunction endclass
endpackage
module automatic auto_mod(input logic [3:0] a, output logic [3:0] y);
  function logic [3:0] g(input logic [3:0] v); logic [3:0] t; t = v; return t; endfunction
  assign y = g(a);
endmodule
module top(input logic [3:0] a, output logic [3:0] y, z, w, u);
  function automatic logic [3:0] f(input logic [3:0] v); logic [3:0] t; t = v + 1; return t; endfunction
  function static logic [3:0] s(input logic [3:0] v); logic [3:0] t; t = v + 1; return t; endfunction
  function logic [3:0] pure_fn(input logic [3:0] v); return ~v; endfunction
  assign y = f(a);
  assign z = s(a);
  assign w = pure_fn(a);
  auto_mod u_auto(.a(a), .y(u));
endmodule)");
    CHECK(rules.count("svlens:implicit-static-subroutine") == 0);
}

TEST_CASE("StyleLint: body parameters and missing defaults are reported",
          "[lint][style][body-parameter][parameter-no-default]") {
    auto rules = styleRules(R"(
module sub #(parameter int W) (input logic [W-1:0] a, output logic [W-1:0] y);
  if (W > 2) begin : g
    parameter int SH = 1;
    assign y = a >> SH;
  end else begin : g2
    assign y = a;
  end
endmodule
module leaf(input logic [7:0] a, output logic [7:0] y);
  parameter int SHIFT = 2;
  assign y = a << SHIFT;
endmodule
module top(input logic [3:0] a, output logic [3:0] y, input logic [7:0] b, output logic [7:0] z);
  sub #(.W(4)) u_sub(.a(a), .y(y));
  leaf u_leaf(.a(b), .y(z));
endmodule)");
    CHECK(rules["svlens:body-parameter"] == 2);
    CHECK(rules["svlens:parameter-no-default"] == 1);
}

TEST_CASE("StyleLint: localparams, defaulted ports, and package localparams are clean",
          "[lint][style][body-parameter][parameter-in-package][negative]") {
    auto rules = styleRules(R"(
package p; localparam int W = 8; endpackage
module sub #(parameter int W = 4, parameter type T = logic) (input logic [W-1:0] a, output logic [W-1:0] y);
  localparam int SH = 1;
  if (W > 2) begin : g
    localparam int K = 1;
    assign y = a >> (SH + K - 1);
  end else begin : g2
    assign y = a;
  end
endmodule
module top(input logic [3:0] a, output logic [3:0] y);
  sub #(.W(p::W - 4)) u_sub(.a(a), .y(y));
endmodule)");
    CHECK(rules.count("svlens:body-parameter") == 0);
    CHECK(rules.count("svlens:parameter-no-default") == 0);
    CHECK(rules.count("svlens:parameter-in-package") == 0);
}

TEST_CASE("StyleLint: package parameters are reported", "[lint][style][parameter-in-package]") {
    auto rules = styleRules(R"(
package p;
  parameter int W = 8;
  parameter logic [1:0] M = 2'd1, N = 2'd2;
  localparam int D = 4;
endpackage
package q; parameter bit E = 1'b1; endpackage
module top(input logic [p::W-1:0] a, output logic [p::W-1:0] y);
  assign y = a;
endmodule)");
    // One finding per package, not per constant.
    CHECK(rules["svlens:parameter-in-package"] == 2);
    CHECK(rules.count("svlens:body-parameter") == 0);
}

TEST_CASE("StyleLint: comma-separated always_ff event lists are reported", "[lint][style][eventlist-comma-always-ff]") {
    auto rules = styleRules(R"(
module top(input logic clk, rst_n, set_n, d, output logic q, r);
  always_ff @(posedge clk, negedge rst_n) if (!rst_n) q <= 1'b0; else q <= d;
  always_ff @(posedge clk or negedge rst_n, negedge set_n)
    if (!rst_n) r <= 1'b0; else if (!set_n) r <= 1'b1; else r <= d;
endmodule)");
    CHECK(rules["svlens:eventlist-comma-always-ff"] == 2);
}

TEST_CASE("StyleLint: 'or' event lists and non-always_ff commas are clean",
          "[lint][style][eventlist-comma-always-ff][negative]") {
    auto rules = styleRules(R"(
module top(input logic clk, rst_n, a, b, d, output logic q, output logic y);
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q <= 1'b0; else q <= d;
  always_comb y = a & b;
endmodule)");
    CHECK(rules.count("svlens:eventlist-comma-always-ff") == 0);
}

TEST_CASE("StyleLint: preprocessor hazards are reported", "[lint][style][default-nettype-leak][macro-string-paste]") {
    auto rules = styleRules(R"(
`define SIG_NAME(x) "sig_``x"
`default_nettype none
module top(input logic a, output logic y);
  assign y = a;
  initial $display(`SIG_NAME(a));
endmodule)");
    CHECK(rules["svlens:default-nettype-leak"] == 1);
    CHECK(rules["svlens:macro-string-paste"] == 1);
}

TEST_CASE("StyleLint: restored nettype and `\" strings are clean",
          "[lint][style][default-nettype-leak][macro-string-paste][negative]") {
    auto rules = styleRules(R"(
`define SIG_NAME(x) `"sig_``x`"
`define PLAIN "plain"
`default_nettype none
module top(input logic a, output logic y);
  assign y = a;
  initial $display(`SIG_NAME(a), `PLAIN);
endmodule
`default_nettype wire
)");
    CHECK(rules.count("svlens:default-nettype-leak") == 0);
    CHECK(rules.count("svlens:macro-string-paste") == 0);
}

TEST_CASE("StyleLint: misindented statements after begin-less bodies are reported", "[lint][style][misindent]") {
    auto rules = styleRules(R"(
module top(input logic en, input logic [3:0] a, output logic [3:0] y, z, w, v);
  always_comb begin
    y = '0; z = '0; w = '0; v = '0;
    if (en)
      y = a;
      z = a;
    for (int i = 0; i < 4; i++)
      w[i] = a[i];
      v = a;
  end
endmodule)");
    CHECK(rules["svlens:misindent"] == 2);
}

TEST_CASE("StyleLint: correctly indented begin-less bodies are clean", "[lint][style][misindent][negative]") {
    auto rules = styleRules(R"(
module top(input logic en, input logic [3:0] a, output logic [3:0] y, z, w);
  always_comb begin
    y = '0; z = '0; w = '0;
    if (en)
      y = a;
    z = a;
    if (en) w = a;
    else
      w = ~a;
    if (en) begin
      y = a;
      z = a;
    end
  end
endmodule)");
    CHECK(rules.count("svlens:misindent") == 0);
}

TEST_CASE("StyleLint: interface port without modport is reported", "[lint][style][interface-port-no-modport]") {
    const std::string iface = R"(
interface bus_if; logic req; logic ack;
  modport mst(output req, input ack); modport slv(input req, output ack);
endinterface
module slvm(bus_if.slv b); assign b.ack = b.req; endmodule
)";
    auto bad = styleRules(iface + R"(
module mstm(bus_if b, input logic go); assign b.req = go; endmodule
module top(input logic go, output logic ack);
  bus_if u_if(); mstm u_m(.b(u_if), .go(go)); slvm u_s(.b(u_if)); assign ack = u_if.ack;
endmodule)");
    CHECK(bad["svlens:interface-port-no-modport"] == 1);
    auto good = styleRules(iface + R"(
module mstm(bus_if b, input logic go); assign b.req = go; endmodule
module top(input logic go, output logic ack);
  bus_if u_if(); mstm u_m(.b(u_if.mst), .go(go)); slvm u_s(.b(u_if)); assign ack = u_if.ack;
endmodule)");
    CHECK(good.count("svlens:interface-port-no-modport") == 0);
}

TEST_CASE("StyleLint: system-function shadowing, action side effects, fork disable, unique0",
          "[lint][style][system-function-name][assert-action-side-effect][disable-fork-label][unique0-priority]") {
    auto rules = styleRules(R"(
module top(input logic clk, input logic [7:0] a, input logic [1:0] s, output logic [3:0] y, output logic z, x);
  int errs;
  function automatic logic [3:0] clog2(input logic [7:0] v); return v[3:0]; endfunction
  assign y = clog2(a);
  always_ff @(posedge clk) assert (a != 0) else errs++;
  initial begin
    fork : f_wait
      @(posedge clk);
      #10;
    join_any
    disable f_wait;
  end
  always_comb begin z = 1'b0; unique0 case (s) 2'd0: z = 1'b1; default: z = 1'b0; endcase end
  always_comb begin x = 1'b0; priority case (s) 2'd0: x = 1'b1; 2'd1: x = 1'b0; endcase end
endmodule)");
    CHECK(rules["svlens:system-function-name"] == 1);
    CHECK(rules["svlens:assert-action-side-effect"] == 1);
    CHECK(rules["svlens:disable-fork-label"] == 1);
    CHECK(rules["svlens:unique0-priority"] == 2);
}

TEST_CASE("StyleLint: plain names, $error actions, disable fork, unique case are clean", "[lint][style][negative]") {
    auto rules = styleRules(R"(
module top(input logic clk, input logic [7:0] a, input logic [1:0] s, output logic [3:0] y, output logic z, x);
  function automatic logic [3:0] low_nib(input logic [7:0] v); return v[3:0]; endfunction
  assign y = low_nib(a);
  always_ff @(posedge clk) assert (a != 0) else $error("zero");
  initial begin
    fork : f_wait
      @(posedge clk);
      #10;
    join_any
    disable fork;
  end
  initial begin : named
    disable named;
  end
  always_comb begin z = 1'b0; unique case (s) 2'd0: z = 1'b1; default: z = 1'b0; endcase end
  always_comb begin x = 1'b0; priority case (s) 2'd0: x = 1'b1; default: x = 1'b0; endcase end
endmodule)");
    CHECK(rules.count("svlens:system-function-name") == 0);
    CHECK(rules.count("svlens:assert-action-side-effect") == 0);
    CHECK(rules.count("svlens:disable-fork-label") == 0);
    CHECK(rules.count("svlens:unique0-priority") == 0);
}

TEST_CASE("StyleLint: $unit declarations are reported, package ones are not", "[lint][style][unit-scope-declaration]") {
    auto bad = styleRules(R"(
localparam int W = 4;
module top(input logic [W-1:0] a, output logic [W-1:0] y); assign y = ~a; endmodule)");
    CHECK(bad["svlens:unit-scope-declaration"] == 1);
    auto good = styleRules(R"(
package cfg_pkg; localparam int W = 4; endpackage
module top import cfg_pkg::*; (input logic [W-1:0] a, output logic [W-1:0] y); assign y = ~a; endmodule)");
    CHECK(good.count("svlens:unit-scope-declaration") == 0);
}

TEST_CASE("StyleLint: adversarial review false positives stay clean", "[lint][style][negative][regression]") {
    auto rules = styleRules(R"(
interface bus_if; logic v, r; modport m(output v, input r); modport s(input v, output r); endinterface
module leaf(bus_if.m b); assign b.v = 1'b0; endmodule
module leaf2(bus_if.s b); assign b.r = 1'b0; endmodule
module mid(bus_if b); leaf u0(.b(b)); leaf2 u1(.b(b)); endmodule
module top(input logic [3:0] a, input logic [1:0] s, output logic q, output logic [3:0] y, output logic [1:0] r);
  bus_if u_if();
  mid u_mid(.b(u_if));
  event e;
  always @(e) q = 1'b1;
  function int pop(input logic [3:0] v);
    pop = 0;
    for (int i = 0; i < 4; i++) pop += v[i];
  endfunction
  function int f(input int v); automatic int tmp; tmp = v + 1; return tmp; endfunction
  task noop; endtask
  always_comb begin
    priority case (s) 2'b00: r = 0; 2'b01: r = 1; 2'b10: r = 2; 2'b11: r = 3; endcase
  end
  assign y = 4'(pop(a) + f(1));
endmodule)");
    CHECK(rules.count("svlens:interface-port-no-modport") == 0);
    CHECK(rules.count("svlens:legacy-always") == 0);
    CHECK(rules.count("svlens:implicit-static-subroutine") == 0);
    CHECK(rules.count("svlens:unique0-priority") == 0);
}

TEST_CASE("StyleLint: tab-indented misindent look-alike is clean", "[lint][style][misindent][negative][regression]") {
    auto rules = styleRules("module top(input logic a, b, output logic x, y);\n"
                            " always_comb begin\n"
                            " x = 0; y = 0;\n"
                            "if (a)\n"
                            "\t\tx = 1;\n"
                            "  y = b;\n"
                            " end\n"
                            "endmodule\n");
    CHECK(rules.count("svlens:misindent") == 0);
}

TEST_CASE("StyleLint: nettype restored in an included footer is clean",
          "[lint][style][default-nettype-leak][negative][regression]") {
    const auto footer =
        std::filesystem::temp_directory_path() / ("style_lint_footer_" + std::to_string(::getpid()) + ".svh");
    std::ofstream(footer) << "`default_nettype wire\n";
    auto rules = styleRules("`default_nettype none\n"
                            "module top(input wire a, output wire q); assign q = a; endmodule\n"
                            "`include \"" +
                            footer.string() + "\"\n");
    std::filesystem::remove(footer);
    CHECK(rules.count("svlens:default-nettype-leak") == 0);
}

TEST_CASE("StyleLint: review misses are reported", "[lint][style][misindent][unique0-priority][regression]") {
    auto rules = styleRules(R"(
module top(input logic [3:0] a, input logic [1:0] s, output logic [3:0] x, output logic y, output logic [1:0] r);
  always_comb begin
    x = 0; y = 0;
    for (int i = 0; i < 4; i++)
      if (a[i])
        x[i] = 1;
      y = 1;
  end
  always_comb begin
    r = 0;
    priority if (s == 0) r = 0;
    else if (s == 1) r = 1;
  end
endmodule)");
    CHECK(rules["svlens:misindent"] == 1);
    CHECK(rules["svlens:unique0-priority"] == 1);
}

TEST_CASE("StyleLint: begin/end and loops inside always_comb/ff/latch are reported",
          "[lint][style][sequential-block-in-always][loop-in-always]") {
    auto rules = styleRules(R"(
module top(input var logic clk, input var logic en, input var logic [3:0] a, output var logic [3:0] y, q, l);
  always_comb begin
    y = '0;
    for (int i = 0; i < 4; i++) y[i] = a[3-i];
  end
  always_ff @(posedge clk)
    for (int i = 0; i < 4; i++) q[i] <= a[i];
  always_ff @(posedge clk) if (en) begin q[0] <= a[0]; end
  always_latch if (en) begin l = a; end
  always_latch if (en) foreach (l[i]) l[i] = a[i];
endmodule)");
    CHECK(rules["svlens:sequential-block-in-always-comb"] == 1);
    CHECK(rules["svlens:sequential-block-in-always-ff"] == 1);
    CHECK(rules["svlens:sequential-block-in-always-latch"] == 1);
    CHECK(rules["svlens:loop-in-always-comb"] == 1);
    CHECK(rules["svlens:loop-in-always-ff"] == 1);
    CHECK(rules["svlens:loop-in-always-latch"] == 1);
}

TEST_CASE("StyleLint: single-statement always blocks and loops elsewhere are clean",
          "[lint][style][sequential-block-in-always][loop-in-always][negative]") {
    auto rules = styleRules(R"(
module top(input var logic clk, input var logic en, input var logic [3:0] a, output var logic [3:0] y, q, l);
  always_comb y = {a[0], a[1], a[2], a[3]};
  always_ff @(posedge clk) q <= a;
  always_latch if (en) l = a;
  initial begin for (int i = 0; i < 4; i++) $display(i); end
  function automatic logic [3:0] rev(input logic [3:0] v);
    for (int i = 0; i < 4; i++) rev[i] = v[3-i];
  endfunction
endmodule)");
    CHECK(rules.count("svlens:sequential-block-in-always-comb") == 0);
    CHECK(rules.count("svlens:sequential-block-in-always-ff") == 0);
    CHECK(rules.count("svlens:sequential-block-in-always-latch") == 0);
    CHECK(rules.count("svlens:loop-in-always-comb") == 0);
    CHECK(rules.count("svlens:loop-in-always-ff") == 0);
    CHECK(rules.count("svlens:loop-in-always-latch") == 0);
}

TEST_CASE("StyleLint: input/output without var and inout without tri are reported per module",
          "[lint][style][input-without-var][output-without-var][inout-without-tri]") {
    auto compiled = testutils::cdc::compileInlineSV(R"(
module sub(input logic a, input wire b, input var logic c, output logic y, output var logic z, inout wire p);
  assign y = a & b;
  assign z = c;
endmodule
module legacy(a, y);
  input a;
  output y;
  assign y = a;
endmodule
module top(input var logic a, input var logic b, output var logic y, output var logic z, output var logic w,
           inout tri p);
  sub u_sub(.a(a), .b(b), .c(a), .y(y), .z(z), .p(p));
  legacy u_legacy(.a(a), .y(w));
endmodule)",
                                                    "style_lint");
    REQUIRE(compiled);
    std::map<std::string, int> rules;
    std::string inputDetail;
    for (const auto& issue : connect::collectStyleLintIssues(*compiled.compilation, "top")) {
        ++rules[issue.ruleId];
        if (issue.ruleId == "svlens:input-without-var" && issue.detail.find("occurrences") != std::string::npos)
            inputDetail = issue.detail;
    }
    // sub (a, b) and legacy (a): one aggregated finding per module.
    CHECK(rules["svlens:input-without-var"] == 2);
    CHECK(inputDetail.find("2 occurrences") != std::string::npos);
    CHECK(rules["svlens:output-without-var"] == 2);
    CHECK(rules["svlens:inout-without-tri"] == 1);
}

TEST_CASE("StyleLint: var ports, tri inout, and interface ports are clean",
          "[lint][style][input-without-var][output-without-var][inout-without-tri][negative]") {
    auto rules = styleRules(R"(
interface bus_if; logic req; modport mst(output req); endinterface
module sub(input var logic a, input var logic [1:0] b, c, output var logic y, inout tri p, bus_if.mst bus);
  assign y = a & b[0] & c[0];
  assign bus.req = a;
endmodule
module top(input var logic a, input var logic [1:0] b, output var logic y, inout tri p);
  bus_if u_if();
  sub u_sub(.a(a), .b(b), .c(b), .y(y), .p(p), .bus(u_if.mst));
endmodule)");
    CHECK(rules.count("svlens:input-without-var") == 0);
    CHECK(rules.count("svlens:output-without-var") == 0);
    CHECK(rules.count("svlens:inout-without-tri") == 0);
}
