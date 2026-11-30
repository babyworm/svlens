#include <catch2/catch_test_macros.hpp>

#include "TestHelpersCdc.h"
#include "lint/LintRules.h"

#include <map>
#include <string>

namespace {

std::map<std::string, int> structuralRules(const std::string& sv, const std::string& top = "top") {
    auto compiled = testutils::cdc::compileInlineSV(sv, "structural_lint");
    REQUIRE(compiled);
    std::map<std::string, int> rules;
    for (const auto& issue : connect::collectStructuralLintIssues(*compiled.compilation, top))
        ++rules[issue.ruleId];
    return rules;
}

int count(const std::map<std::string, int>& rules, const std::string& rule) {
    auto it = rules.find("svlens:" + rule);
    return it == rules.end() ? 0 : it->second;
}

} // namespace

TEST_CASE("StructuralLint: positional connections and defparam", "[lint][structural]") {
    auto bad = structuralRules(R"(
module sub #(parameter int W = 4, parameter int D = 2) (input logic a, input logic b, output logic y);
  assign y = a & ~b;
endmodule
module top(input logic a, input logic b, output logic y, output logic z);
  sub #(2, 4) u0(b, a, y);
  sub u1(.a(a), .b(b), .y(z));
  defparam u1.W = 8;
endmodule)");
    CHECK(count(bad, "positional-port-connection") == 1);
    CHECK(count(bad, "positional-parameter") == 1);
    CHECK(count(bad, "defparam") == 1);

    auto good = structuralRules(R"(
module sub #(parameter int W = 4, parameter int D = 2) (input logic a, input logic b, output logic y);
  assign y = a & ~b;
endmodule
module one(output logic y); assign y = 1'b0; endmodule
module top(input logic a, input logic b, output logic y, output logic z);
  sub #(.W(2), .D(4)) u0(.a(b), .b(a), .y(y));
  one u1(z);
endmodule)");
    CHECK(count(good, "positional-port-connection") == 0);
    CHECK(count(good, "positional-parameter") == 0);
    CHECK(count(good, "defparam") == 0);
}

TEST_CASE("StructuralLint: implicit nets", "[lint][structural]") {
    auto bad = structuralRules(R"(
module sub(input logic a, output logic y); assign y = ~a; endmodule
module top(input logic a, output logic y, output logic w);
  sub u0(.a(a), .y(mid));
  sub u1(.a(mid), .y(y));
  assign imp = a;
  assign w = imp;
endmodule)");
    CHECK(count(bad, "implicit-net") == 2);

    auto good = structuralRules(R"(
module sub(input logic a, output logic y); assign y = ~a; endmodule
module top(a, y);
  input a;
  output y;
  wire mid;
  sub u0(.a(a), .y(mid));
  sub u1(.a(mid), .y(y));
endmodule)");
    CHECK(count(good, "implicit-net") == 0);
}

TEST_CASE("StructuralLint: port range order and declaration ranges", "[lint][structural]") {
    auto bad = structuralRules(R"(
module leaf(input logic [0:3] a, output logic [7:0] y);
  logic [3:-1] t;
  logic [7:0] rom [3:0];
  assign t = {a, 1'b0};
  assign rom[0] = 8'h11;
  assign rom[1] = 8'h22;
  assign rom[2] = 8'h33;
  assign rom[3] = {4'h0, t[3:0]};
  assign y = rom[a[0:1]];
endmodule
module top(input logic [3:0] a, output logic [7:0] y);
  leaf u(.a(a), .y(y));
endmodule)");
    CHECK(count(bad, "port-range-order") == 1);
    CHECK(count(bad, "negative-range") == 1);
    CHECK(count(bad, "unpacked-range-descending") == 1);

    auto good = structuralRules(R"(
module leaf(input logic [3:0] a, input logic b, output logic [7:0] y);
  logic [4:0] t;
  logic [7:0] rom [4];
  assign t = {a, b};
  assign rom[0] = 8'h11;
  assign rom[1] = 8'h22;
  assign rom[2] = 8'h33;
  assign rom[3] = {3'h0, t};
  assign y = rom[a[1:0]] ^ {4'h0, a};
endmodule
module top(input logic [3:0] a, input logic b, output logic [7:0] y);
  logic [3:0] w;
  assign w = a;
  leaf u(.a(w), .b(b), .y(y));
endmodule)");
    CHECK(count(good, "port-range-order") == 0);
    CHECK(count(good, "negative-range") == 0);
    CHECK(count(good, "unpacked-range-descending") == 0);
}

TEST_CASE("StructuralLint: port usage", "[lint][structural]") {
    auto bad = structuralRules(R"(
module drv(input logic a, output logic y); assign y = ~a; endmodule
module top(input logic [7:0] a, input wire b, output logic y, output logic z, output wire w);
  assign y = a[0] & a[3];
  assign z = y | a[1];
  drv u0(.a(a[2]), .y(b));
  assign w = b;
endmodule)");
    CHECK(count(bad, "input-bits-unread") == 1);
    CHECK(count(bad, "output-read-back") == 1);
    CHECK(count(bad, "input-port-driven") == 1);

    auto good = structuralRules(R"(
module drv(input logic a, output logic y); assign y = ~a; endmodule
module top(input logic clk, input logic [7:0] a, input wire b, output logic [3:0] cnt, output logic z,
           output wire w);
  logic unused;
  logic t;
  assign unused = ^a[7:4];
  always_ff @(posedge clk) cnt <= cnt + {3'b0, a[0]};
  drv u0(.a(a[1]), .y(t));
  assign z = t ^ a[2] ^ a[3];
  assign w = b;
endmodule)");
    CHECK(count(good, "input-bits-unread") == 0);
    CHECK(count(good, "output-read-back") == 0);
    CHECK(count(good, "input-port-driven") == 0);
}

TEST_CASE("StructuralLint: partially driven buses and split registers", "[lint][structural]") {
    auto bad = structuralRules(R"(
module top(input logic clk, input logic [3:0] a, output logic [3:0] y, output logic [3:0] u,
           output logic [1:0] q);
  logic [3:0] t;
  assign y[1:0] = a[1:0];
  assign t[1:0] = a[3:2];
  assign u = t;
  always @(posedge clk) q[0] <= a[0];
  always @(posedge clk) q[1] <= a[1];
endmodule)");
    CHECK(count(bad, "partially-driven") == 2);
    CHECK(count(bad, "bus-split-across-blocks") == 1);

    auto good = structuralRules(R"(
package p;
  typedef struct packed { logic [3:0] d; logic v; } s_t;
endpackage
module top(input logic clk, input logic [3:0] a, output logic [3:0] y, output logic [3:0] q,
           output p::s_t [1:0] s, output logic [3:0] m);
  logic [3:0] t;
  logic [3:0] mem [2];
  assign y[1:0] = a[1:0];
  assign y[3:2] = a[3:2];
  assign t[1:0] = a[1:0];
  for (genvar i = 0; i < 4; i++) begin : g_bit
    always_ff @(posedge clk) q[i] <= a[i];
  end
  always_comb begin
    for (int i = 0; i < 2; i++) begin
      s[i].d = a;
      s[i].v = t[i];
    end
  end
  always_ff @(posedge clk) mem[a[0]] <= a;
  assign m = mem[0][3:0] ^ mem[a[1]][3:0];
endmodule)");
    CHECK(count(good, "partially-driven") == 0);
    CHECK(count(good, "bus-split-across-blocks") == 0);
    CHECK(count(good, "array-element-unread") == 0);
}

TEST_CASE("StructuralLint: tristates and floating inouts", "[lint][structural]") {
    auto bad = structuralRules(R"(
module pad(input logic en, input logic d, inout wire io);
  assign io = en ? d : 1'bz;
endmodule
module top(input logic e0, input logic e1, input logic d0, input logic d1, output wire bus, output logic y);
  wire flt;
  assign bus = e0 ? d0 : 1'bz;
  assign bus = e1 ? d1 : 1'bz;
  pad u_pad(.en(e0), .d(d0), .io(flt));
  assign y = d1;
endmodule)");
    CHECK(count(bad, "tristate-in-core") == 1);
    CHECK(count(bad, "tristate-contention") == 1);
    CHECK(count(bad, "floating-inout") == 1);

    auto good = structuralRules(R"(
module pad(input logic en, input logic d, inout wire io);
  assign io = en ? d : 1'bz;
endmodule
module top(input logic e0, input logic e1, input logic [1:0] sel, input logic d0, input logic d1,
           inout wire bus, inout wire bus2, inout wire pin);
  assign bus = e0 ? d0 : 1'bz;
  assign bus = (e1 & ~e0) ? d1 : 1'bz;
  assign bus2 = (sel == 2'd0) ? d0 : 1'bz;
  assign bus2 = (sel == 2'd1) ? d1 : 1'bz;
  pad u_pad(.en(e0), .d(d0), .io(pin));
endmodule)");
    CHECK(count(good, "tristate-in-core") == 0);
    CHECK(count(good, "tristate-contention") == 0);
    CHECK(count(good, "floating-inout") == 0);
}

TEST_CASE("StructuralLint: functions", "[lint][structural]") {
    auto bad = structuralRules(R"(
module top(input logic clk, input logic [3:0] a, input logic [3:0] k, output logic [7:0] y,
           output logic [3:0] p, output logic [3:0] q, output logic [3:0] r);
  logic [3:0] g;
  function automatic logic [7:0] half(input logic [3:0] x);
    half[3:0] = x;
  endfunction
  function automatic logic [3:0] lost(input logic [3:0] x);
    logic [3:0] t;
    lost = x;
    t = ~x;
  endfunction
  function automatic logic [3:0] side(input logic [3:0] x);
    g = x;
    return x ^ k;
  endfunction
  function automatic logic [7:0] tri_sum(input logic [3:0] n);
    if (n == 0) return 8'd0;
    return n + tri_sum(n - 1);
  endfunction
  assign y = half(a) ^ tri_sum(a);
  assign p = lost(a);
  always_ff @(posedge clk) q <= side(a);
  assign r = g;
endmodule)");
    CHECK(count(bad, "function-result-partial") == 1);
    CHECK(count(bad, "function-last-not-result") == 1);
    CHECK(count(bad, "function-side-effect") == 1);
    CHECK(count(bad, "function-reads-global") == 1);
    CHECK(count(bad, "recursive-function") == 1);

    auto good = structuralRules(R"(
module top #(parameter int K = 3) (input logic [3:0] a, input logic [3:0] k, output logic [7:0] y,
                                   output logic [3:0] p);
  localparam logic [3:0] Mask = 4'hA;
  function automatic logic [7:0] full(input logic [3:0] x);
    full = '0;
    full[3:0] = x & Mask;
  endfunction
  function automatic logic [3:0] last(input logic [3:0] x, input logic [3:0] kk);
    logic [3:0] t;
    t = x | kk;
    last = t + 4'(K);
  endfunction
  assign y = full(a);
  assign p = last(a, k);
endmodule)");
    CHECK(count(good, "function-result-partial") == 0);
    CHECK(count(good, "function-last-not-result") == 0);
    CHECK(count(good, "function-side-effect") == 0);
    CHECK(count(good, "function-reads-global") == 0);
    CHECK(count(good, "recursive-function") == 0);
}

TEST_CASE("StructuralLint: naming, hierarchy, arrays, and init attributes", "[lint][structural]") {
    auto bad = structuralRules(R"(
module child(input logic [3:0] a, output logic [3:0] y);
  logic [3:0] internal;
  assign internal = ~a;
  assign y = a;
endmodule
module top(input logic clk, input logic [3:0] a, input logic [1:0] wa, output logic [3:0] y,
           output logic [3:0] z, output logic [3:0] m, output logic s, output logic w);
  logic [3:0] x;
  logic [3:0] signal;
  logic [3:0] mem [0:3];
  (* init = 1'b1 *) wire r;
  child u(.a(a), .y(y));
  assign z = u.internal;
  assign x = ~a;
  always_comb begin : blk
    logic [3:0] x;
    x = a;
    signal = x;
  end
  always @(posedge clk) mem[wa] <= a;
  assign m = mem[0] ^ mem[1] ^ mem[2];
  assign s = ^signal;
  assign r = a[0] & a[1];
  assign w = r;
endmodule)");
    CHECK(count(bad, "hierarchical-reference") == 1);
    CHECK(count(bad, "name-shadowing") == 1);
    CHECK(count(bad, "reserved-name") == 1);
    CHECK(count(bad, "array-element-unread") == 1);
    CHECK(count(bad, "init-on-comb-net") == 1);

    auto good = structuralRules(R"(
interface bus_if; logic v; modport m(input v); endinterface
module child(input logic [3:0] a, output logic [3:0] y, bus_if.m b);
  assign y = a ^ {4{b.v}};
endmodule
module top(input logic clk, input logic [3:0] a, input logic [1:0] wa, input logic [1:0] ra,
           output logic [3:0] y, output logic [3:0] m, output logic q);
  bus_if b();
  logic [3:0] x;
  logic [3:0] sig_a;
  logic [3:0] mem [0:3];
  (* init = 1'b1 *) logic r;
  assign b.v = a[0];
  child u(.a(a), .y(y), .b(b));
  assign x = ~a;
  always_comb begin : blk
    logic [3:0] x_loc;
    x_loc = a;
    sig_a = x_loc ^ x;
  end
  always @(posedge clk) mem[wa] <= sig_a;
  assign m = mem[ra];
  always_ff @(posedge clk) r <= a[1];
  assign q = r;
endmodule)");
    CHECK(count(good, "hierarchical-reference") == 0);
    CHECK(count(good, "name-shadowing") == 0);
    CHECK(count(good, "reserved-name") == 0);
    CHECK(count(good, "array-element-unread") == 0);
    CHECK(count(good, "init-on-comb-net") == 0);
}

TEST_CASE("StructuralLint: adversarial review regressions", "[lint][structural]") {
    // Enables over overlapping slices of one signal: sel==2'b01 implies !sel[1].
    auto exclusive = structuralRules(R"(
module top(input wire pin, input logic [1:0] sel, input logic d, e, output logic f, inout wire b);
  assign f = (pin === 1'bz);
  assign b = (sel == 2'b01) ? d : 1'bz;
  assign b = sel[1] ? e : 1'bz;
endmodule)");
    CHECK(count(exclusive, "tristate-contention") == 0);
    CHECK(count(exclusive, "tristate-in-core") == 0); // a 'z in a comparison drives nothing

    auto overlapping = structuralRules(R"(
module top(input logic [1:0] sel, input logic d, e, inout wire b);
  assign b = (sel == 2'b11) ? d : 1'bz;
  assign b = sel[1] ? e : 1'bz;
endmodule)");
    CHECK(count(overlapping, "tristate-contention") == 1);

    auto coreZ = structuralRules(R"(
module top(input logic en, input logic [1:0] d, output logic [3:0] y);
  assign y = {d, en ? 2'b00 : 2'bzz};
endmodule)");
    CHECK(count(coreZ, "tristate-in-core") == 1);

    // An input passed to a child inout drives nothing unless the child does.
    auto passive = structuralRules(R"(
module sub(inout wire io); endmodule
module top(input wire a); sub u(.io(a)); endmodule)");
    CHECK(count(passive, "input-port-driven") == 0);

    auto active = structuralRules(R"(
module leaf(inout wire p, input logic en); assign p = en ? 1'b1 : 1'bz; endmodule
module sub(inout wire io, input logic en); leaf l(.p(io), .en(en)); endmodule
module top(input wire a, input logic en); sub u(.io(a), .en(en)); endmodule)");
    CHECK(count(active, "input-port-driven") == 1);

    // A recursive constant function used only in a range, or never called, is fine.
    auto constant = structuralRules(R"(
package p;
  function automatic int clog2r(int n); return (n <= 1) ? 0 : 1 + clog2r((n + 1) / 2); endfunction
  function automatic int fib(int n); return n < 2 ? n : fib(n - 1) + fib(n - 2); endfunction
endpackage
module top #(parameter int N = 16)(input logic [p::clog2r(N)-1:0] a, output logic [3:0] y);
  assign y = a;
endmodule)");
    CHECK(count(constant, "recursive-function") == 0);

    auto called = structuralRules(R"(
package p;
  function automatic int fib(int n); return n < 2 ? n : fib(n - 1) + fib(n - 2); endfunction
  function automatic int wrap(int n); return fib(n); endfunction
endpackage
module top(input logic [3:0] a, output int y); assign y = p::wrap(a); endmodule)");
    CHECK(count(called, "recursive-function") == 1);

    // A part-select actual keeps the declared bit order of its base.
    auto partSelect = structuralRules(R"(
module sub(input logic [0:3] v, output logic y); assign y = ^v; endmodule
module top(input logic [7:0] a, output logic y); sub u(.v(a[3:0]), .y(y)); endmodule)");
    CHECK(count(partSelect, "port-range-order") == 1);

    auto sameOrder = structuralRules(R"(
module sub(input logic [3:0] v, output logic y); assign y = ^v; endmodule
module top(input logic [7:0] a, output logic y); sub u(.v(a[7:4]), .y(y)); endmodule)");
    CHECK(count(sameOrder, "port-range-order") == 0);

    // Formal arguments and generate-block declarations can hide module signals.
    auto shadow = structuralRules(R"(
module top(input logic [7:0] data, output logic [7:0] q, output logic [7:0] r);
  function automatic logic [7:0] inv(input logic [7:0] data); return ~data; endfunction
  logic [7:0] t;
  assign t = data;
  assign q = inv(t);
  if (1) begin : g
    logic [7:0] t;
    assign t = ~data;
    assign r = t;
  end
endmodule)");
    CHECK(count(shadow, "name-shadowing") == 2);

    auto noShadow = structuralRules(R"(
module top(input logic [7:0] data, output logic [7:0] q, output logic [7:0] r);
  function automatic logic [7:0] inv(input logic [7:0] v); return ~v; endfunction
  assign q = inv(data);
  if (1) begin : g
    logic [7:0] u;
    assign u = ~data;
    assign r = u;
  end
endmodule)");
    CHECK(count(noShadow, "name-shadowing") == 0);
}
