#include <catch2/catch_test_macros.hpp>

#include "TestHelpersCdc.h"
#include "lint/LintRules.h"

#include <map>
#include <string>

namespace {

std::map<std::string, int> proceduralRules(const std::string& sv, const std::string& top = "top") {
    auto compiled = testutils::cdc::compileInlineSV(sv, "proc_lint");
    REQUIRE(compiled);
    std::map<std::string, int> rules;
    for (const auto& issue : connect::collectProceduralLintIssues(*compiled.compilation, top))
        ++rules[issue.ruleId];
    return rules;
}

int count(const std::map<std::string, int>& rules, const std::string& rule) {
    const auto it = rules.find("svlens:" + rule);
    return it == rules.end() ? 0 : it->second;
}

} // namespace

TEST_CASE("ProceduralLint: sensitivity list defects", "[lint][procedural][sensitivity]") {
    auto rules = proceduralRules(R"(
module top(input logic a, b, c, s, output logic y, z, w);
  logic t;
  always @(a or b) begin if (s) y = a; else y = b; end
  always @(a or b or c) z = a & b;
  always @(a or b or t) begin t = a ^ b; w = t; end
endmodule)");
    CHECK(count(rules, "sensitivity-missing") == 1);
    CHECK(count(rules, "sensitivity-unread") == 1);
    CHECK(count(rules, "sensitivity-assigned") == 1);
}

TEST_CASE("ProceduralLint: complete sensitivity lists and @* are clean", "[lint][procedural][sensitivity][negative]") {
    auto rules = proceduralRules(R"(
module top #(parameter bit P = 1'b1) (input logic a, b, s, output logic y, z);
  always @(a or b or s) begin if (s) y = a & P; else y = b; end
  always @* z = a | b;
endmodule)");
    CHECK(count(rules, "sensitivity-missing") == 0);
    CHECK(count(rules, "sensitivity-unread") == 0);
    CHECK(count(rules, "sensitivity-assigned") == 0);
    CHECK(count(rules, "sensitivity-empty") == 0);
}

TEST_CASE("ProceduralLint: empty @* and mixed edge/level event lists", "[lint][procedural][events]") {
    auto rules = proceduralRules(R"(
module top(input logic clk, rst_n, en, d, output logic y, q, r);
  always @* y = 1'b1;
  always @(posedge clk or en) if (en) q <= d;
  always_ff @(posedge clk or rst_n) if (!rst_n) r <= 1'b0; else r <= d;
endmodule)");
    CHECK(count(rules, "sensitivity-empty") == 1);
    CHECK(count(rules, "mixed-edge-level") == 2);
}

TEST_CASE("ProceduralLint: edge-only flops are clean", "[lint][procedural][events][negative]") {
    auto rules = proceduralRules(R"(
module top(input logic clk, rst_n, d, output logic q);
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q <= 1'b0; else q <= d;
endmodule)");
    CHECK(count(rules, "mixed-edge-level") == 0);
    CHECK(count(rules, "sensitivity-assigned") == 0);
    CHECK(count(rules, "always-no-delay") == 0);
}

TEST_CASE("ProceduralLint: always blocks without waits or event control", "[lint][procedural][timing]") {
    auto rules = proceduralRules(R"(
module top(input logic [3:0] i, output logic [3:0] o, output logic t, u);
  always begin #0 t = ~t; end
  always begin if (i[0]) #1 o = i; end
  always begin u = i[1]; #5; end
endmodule)");
    CHECK(count(rules, "always-no-delay") == 2);
    CHECK(count(rules, "always-no-event-control") == 3);
    CHECK(count(rules, "delay-ignored") == 3);
}

TEST_CASE("ProceduralLint: delays ignored by synthesis", "[lint][procedural][delay]") {
    auto rules = proceduralRules(R"(
module top(input logic clk, a, d, output logic q, output wire y, z);
  assign #1 y = a;
  assign #(1,2) z = a;
  always @(posedge clk) q <= #1 d;
endmodule)");
    CHECK(count(rules, "delay-ignored") == 3);

    auto clean = proceduralRules(R"(
module top(input logic clk, a, d, output logic q, output wire y);
  assign y = a;
  always @(posedge clk) q <= d;
endmodule)");
    CHECK(count(clean, "delay-ignored") == 0);
}

TEST_CASE("ProceduralLint: latches in level-sensitive always blocks", "[lint][procedural][latch]") {
    auto rules = proceduralRules(R"(
module top(input logic en, d, s, a, b, input logic [1:0] sel, output logic q, x, y, z);
  always @* if (en) q = d;
  always @* begin
    if (s) begin x = a; y = b; end
    else   begin x = b; end
  end
  always @(*) begin
    case (sel)
      2'd0: z = a;
      2'd1: z = b;
      default: ;
    endcase
  end
endmodule)");
    CHECK(count(rules, "latch-inferred") == 3);
}

TEST_CASE("ProceduralLint: fully assigned combinational blocks infer no latch", "[lint][procedural][latch][negative]") {
    auto rules = proceduralRules(R"(
typedef enum logic [1:0] {A, B, C, D} e_t;
module top #(parameter bit P = 1'b1) (input logic en, d, a, b, input logic [1:0] sel, input e_t st,
           output logic q, z, w, v, u, output logic [3:0] r);
  always @* begin q = 1'b0; if (en) q = d; end
  always @* begin
    case (sel)
      2'd0: z = a; 2'd1: z = b; 2'd2: z = a; 2'd3: z = b;
    endcase
  end
  always @* begin
    unique case (sel)
      2'd0: w = a;
      2'd1: w = b;
    endcase
  end
  always @* case (st) A: v = a; B: v = b; C: v = a; D: v = b; endcase
  always @* if (P) u = a;
  always @* for (int i = 0; i < 4; i++) r[i] = a;
endmodule)");
    CHECK(count(rules, "latch-inferred") == 0);
}

TEST_CASE("ProceduralLint: unconditional reassignment overrides earlier ones", "[lint][procedural][override]") {
    auto rules = proceduralRules(R"(
module top(input logic a, b, s, clk, output logic y, q);
  always @(*) begin
    y = a;
    if (s) y = b;
    y = a | b;
  end
  always_ff @(posedge clk) begin q <= a; q <= b; end
endmodule)");
    CHECK(count(rules, "overridden-assignment") == 2);

    auto clean = proceduralRules(R"(
module top(input logic a, b, s, output logic y, z, output logic [3:0] w);
  logic t;
  always_comb begin y = a; if (s) y = b; end
  always_comb begin t = a; z = t; t = b; end
  always_comb begin w = '0; w = {a, b, a, b}; end
  always_comb begin w = '0; w[1:0] = {a, b}; end
endmodule)");
    CHECK(count(clean, "overridden-assignment") == 0);
}

TEST_CASE("ProceduralLint: case style rules", "[lint][procedural][case]") {
    auto rules = proceduralRules(R"(
module top(input logic [1:0] s, input logic a, b, output logic x, y, z, e);
  always_comb begin casex (s) 2'b1x: x = a; default: x = b; endcase end
  always_comb begin casez (s) 2'b1?: y = a; default: y = b; endcase end
  always_comb begin case (s) 3'd0: z = a; 3'd1: z = b; default: z = 1'b0; endcase end
  assign e = (s === 2'b01);
endmodule)");
    CHECK(count(rules, "casex") == 1);
    CHECK(count(rules, "casez") == 1);
    CHECK(count(rules, "case-item-width") == 2);
    CHECK(count(rules, "case-equality") == 1);

    auto clean = proceduralRules(R"(
module top(input logic [1:0] s, input logic a, b, output logic z, e);
  always_comb begin case (s) 2'd0: z = a; 1: z = b; default: z = 1'b0; endcase end
  assign e = (s == 2'b01);
endmodule)");
    CHECK(count(clean, "case-item-width") == 0);
    CHECK(count(clean, "case-equality") == 0);
    CHECK(count(clean, "casex") == 0);
}

TEST_CASE("ProceduralLint: initial blocks in RTL", "[lint][procedural][initial]") {
    auto rules = proceduralRules(R"(
module top(input logic clk, d, output logic q, r);
  initial q <= 1'b0;
  initial r = 1'b0;
  always @(posedge clk) begin q <= d; r <= d; end
endmodule)");
    CHECK(count(rules, "initial-block") == 2);
    CHECK(count(rules, "nonblocking-in-initial") == 1);

    auto clean = proceduralRules(R"(
module top(input logic clk, d, output logic q);
  logic [7:0] mem [4];
  initial $readmemh("init.hex", mem);
  always @(posedge clk) q <= d ^ mem[0][0];
endmodule)");
    CHECK(count(clean, "initial-block") == 0);
}

TEST_CASE("ProceduralLint: loop rules", "[lint][procedural][loop]") {
    auto rules = proceduralRules(R"(
module top(input logic [7:0] d, input logic [2:0] n, output logic p, q, output logic [7:0] y);
  logic [3:0] i;
  always @(*) begin
    p = 1'b0;
    for (i = 0; i < 8; i = i + 1) p = p ^ d[i];
  end
  always_comb begin
    q = 1'b0;
    for (int k = 0; k < n; k++) q = q ^ d[k];
  end
  always_comb begin
    y = '0;
    for (int j = 0; j < 8; j++) begin
      y[j] = d[j];
      if (d[j]) j = j + 1;
    end
  end
endmodule)");
    CHECK(count(rules, "loop-variable-outside") == 1);
    CHECK(count(rules, "loop-index-type") == 1);
    CHECK(count(rules, "loop-bound-nonconst") == 1);
    CHECK(count(rules, "loop-var-modified") == 1);

    auto clean = proceduralRules(R"(
module top(input logic [7:0] d, output logic p);
  always_comb begin
    p = 1'b0;
    for (int i = 0; i < $bits(d); i++) p = p ^ d[i];
  end
endmodule)");
    CHECK(count(clean, "loop-variable-outside") == 0);
    CHECK(count(clean, "loop-index-type") == 0);
    CHECK(count(clean, "loop-bound-nonconst") == 0);
    CHECK(count(clean, "loop-var-modified") == 0);
}

TEST_CASE("ProceduralLint: FSM reachability, dead states and reset", "[lint][procedural][fsm]") {
    auto rules = proceduralRules(R"(
module top(input logic clk, rst_n, go, output logic busy, idle);
  typedef enum logic [1:0] {IDLE, RUN, HALT, ORPHAN} st_t;
  st_t st, nx;
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) st <= IDLE; else st <= nx;
  always_comb begin
    nx = st;
    case (st)
      IDLE:   if (go) nx = RUN;
      RUN:    nx = HALT;
      HALT:   nx = HALT;
      ORPHAN: nx = IDLE;
    endcase
  end
  assign busy = (st == RUN);

  typedef enum logic [1:0] {A, B, C} s2_t;
  s2_t s2, n2;
  always_ff @(posedge clk) s2 <= n2;
  always_comb begin
    n2 = s2;
    case (s2) A: if (go) n2 = B; B: n2 = C; C: n2 = A; default: n2 = A; endcase
  end
  assign idle = (s2 == A);
endmodule)");
    CHECK(count(rules, "fsm-unreachable-state") == 1);
    CHECK(count(rules, "fsm-dead-state") == 1);
    CHECK(count(rules, "fsm-no-reset") == 1);

    auto clean = proceduralRules(R"(
module top(input logic clk, rst_n, go, output logic busy);
  typedef enum logic [2:0] {IDLE, RUN, DONE, ERR} st_t;
  st_t st, nx;
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) st <= IDLE; else st <= nx;
  always_comb begin
    nx = st;
    unique case (st)
      IDLE: if (go) nx = RUN;
      RUN:  nx = DONE;
      DONE: nx = IDLE;
      ERR:  nx = IDLE;
      default: nx = ERR;
    endcase
  end
  assign busy = (st == RUN);
endmodule)");
    CHECK(count(clean, "fsm-unreachable-state") == 0);
    CHECK(count(clean, "fsm-dead-state") == 0);
    CHECK(count(clean, "fsm-no-reset") == 0);
}

TEST_CASE("ProceduralLint: flop init values, timed tasks and assignment styles", "[lint][procedural][style]") {
    auto rules = proceduralRules(R"(
module top(input logic clk, en, d, output logic q, l, output logic [3:0] cnt, output logic t);
  logic r = 1'b0;
  always @(posedge clk) r <= d;
  assign q = r;
  always_latch if (en) l = d;
  logic [3:0] c;
  always_ff @(posedge clk) c++;
  assign cnt = c;
  task automatic do_load(input logic v, output logic o);
    @(posedge clk);
    o = v;
  endtask
  always @(posedge clk) do_load(d, t);
endmodule)");
    CHECK(count(rules, "flop-init-value") == 1);
    CHECK(count(rules, "blocking-in-latch") == 1);
    CHECK(count(rules, "incdec-in-ff") == 1);
    CHECK(count(rules, "task-timing-in-rtl") == 1);

    auto clean = proceduralRules(R"(
module top(input logic clk, en, d, output logic l, output logic [3:0] cnt);
  always_latch if (en) l <= d;
  always_ff @(posedge clk) begin
    cnt <= cnt + 4'd1;
    for (int i = 0; i < 2; i++) ;
  end
endmodule)");
    CHECK(count(clean, "blocking-in-latch") == 0);
    CHECK(count(clean, "incdec-in-ff") == 0);
}

TEST_CASE("ProceduralLint: always_comb reads before assignment", "[lint][procedural][order]") {
    auto rules = proceduralRules(R"(
module top(input logic a, b, output logic y, z);
  logic t, u;
  always_comb begin y = t & b; t = a; end
  always_comb begin u = a; z = u & b; end
endmodule)");
    CHECK(count(rules, "comb-read-before-write") == 1);
}

TEST_CASE("ProceduralLint: single-block FSMs use the reset branch as reset", "[lint][procedural][fsm][single-block]") {
    // Sync reset written in the same always_ff as the state case: has a reset.
    auto sync = proceduralRules(R"(
module top(input logic clk, rst, output logic busy);
  typedef enum logic [1:0] {S0, S1, S2} st_t;
  st_t st;
  always_ff @(posedge clk) begin
    if (rst) st <= S0;
    else case (st) S0: st <= S1; S1: st <= S2; S2: st <= S0; endcase
  end
  assign busy = st != S0;
endmodule)");
    CHECK(count(sync, "fsm-no-reset") == 0);
    CHECK(count(sync, "fsm-unreachable-state") == 0);
    CHECK(count(sync, "fsm-dead-state") == 0);

    // Async reset: reachability still runs, S2 and S3 are unreachable.
    auto async = proceduralRules(R"(
module top(input logic clk, rst_n, go, output logic busy);
  typedef enum logic [1:0] {S0, S1, S2, S3} st_t;
  st_t st;
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) st <= S0;
    else case (st) S0: if (go) st <= S1; S1: st <= S0; S2: st <= S3; S3: st <= S3; endcase
  end
  assign busy = st != S0;
endmodule)");
    CHECK(count(async, "fsm-unreachable-state") == 2);
    CHECK(count(async, "fsm-no-reset") == 0);

    // No reset at all is still reported.
    auto none = proceduralRules(R"(
module top(input logic clk, output logic busy);
  typedef enum logic [1:0] {S0, S1, S2} st_t;
  st_t st;
  always_ff @(posedge clk) case (st) S0: st <= S1; S1: st <= S2; S2: st <= S0; endcase
  assign busy = st != S0;
endmodule)");
    CHECK(count(none, "fsm-no-reset") == 1);
}

TEST_CASE("ProceduralLint: reads in function bodies and assertions count", "[lint][procedural][deep-reads]") {
    auto rules = proceduralRules(R"(
module top(input logic [3:0] a, b, output logic [3:0] q, y, y3, y4);
  function automatic logic [3:0] f(input logic [3:0] x); return x ^ b; endfunction
  always @(a or b) q = f(a);
  logic [3:0] t, u;
  function automatic logic [3:0] rd(); return t; endfunction
  always @* begin t = a; y = rd(); t = ~a; y3 = t; end
  always_comb begin u = a; assert (u != 4'hF); u = b; y4 = u; end
endmodule)");
    CHECK(count(rules, "sensitivity-unread") == 0);
    CHECK(count(rules, "overridden-assignment") == 0);

    // A genuinely dead store is still reported.
    auto dead = proceduralRules(R"(
module top(input logic [3:0] a, b, output logic [3:0] y);
  logic [3:0] t;
  always_comb begin t = a; t = b; y = t; end
endmodule)");
    CHECK(count(dead, "overridden-assignment") == 1);
}

TEST_CASE("ProceduralLint: unique if covers the whole else-if chain", "[lint][procedural][latch][unique]") {
    auto rules = proceduralRules(R"(
module top(input logic [1:0] s, input logic a, output logic y, z);
  always @* begin
    unique if (s == 0) y = 0; else if (s == 1) y = 1; else if (s == 2) y = a;
  end
  always @* begin
    if (s == 0) z = 0; else if (s == 1) z = 1;
  end
endmodule)");
    CHECK(count(rules, "latch-inferred") == 1); // z only
}

TEST_CASE("ProceduralLint: bit-select sensitivity lists are checked per bit", "[lint][procedural][sensitivity]") {
    auto rules = proceduralRules(R"(
module top(input logic [1:0] a, output logic y, output logic [1:0] z);
  always @(a[0]) y = a[1];
  always @(a[0] or a[1]) z = a[1:0];
endmodule)");
    CHECK(count(rules, "sensitivity-missing") == 1);
}
