#include <catch2/catch_test_macros.hpp>

#include "TestHelpersCdc.h"
#include "lint/LintRules.h"

#include <map>
#include <string>

namespace {

std::map<std::string, int> rcRules(const std::string& sv, const std::string& top) {
    auto compiled = testutils::cdc::compileInlineSV(sv, "reset_clock_lint");
    REQUIRE(compiled);
    std::map<std::string, int> rules;
    for (const auto& issue : connect::collectResetClockLintIssues(*compiled.compilation, top))
        ++rules[issue.ruleId];
    return rules;
}

// Two-flop reset synchronizer shared by the tests.
const std::string kSync = R"(
module rsync(input logic clk, arst_n, output logic srst_n);
  logic s1;
  always_ff @(posedge clk or negedge arst_n)
    if (!arst_n) begin s1 <= 1'b0; srst_n <= 1'b0; end
    else begin s1 <= 1'b1; srst_n <= s1; end
endmodule
)";

} // namespace

TEST_CASE("ResetClockLint: static constant clock versus a runtime test-mode clock", "[lint][reset-clock]") {
    auto rules = rcRules(R"(
module sampler(input logic clk, d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
module top(input logic clk_test, scan_mode_i, d, output logic a, b, c);
  wire tied_low = 1'b0;
  wire tied_high = ~tied_low;
  wire parked_clk = 1'b0;
  wire selected_clk = scan_mode_i ? clk_test : parked_clk;
  sampler u_a(tied_low, d, a), u_b(tied_high, d, b), u_c(selected_clk, d, c);
endmodule
)",
                         "top");
    // One report for the same constant source seen through a wire or inverter.
    CHECK(rules["svlens:clock-tied-constant"] == 1);
}

TEST_CASE("ResetClockLint: flop process shape", "[lint][reset-clock]") {
    SECTION("dual-edge clock") {
        auto r = rcRules("module t(input logic clk, d, output logic q);\n"
                         "  always @(posedge clk or negedge clk) q <= d;\nendmodule",
                         "t");
        CHECK(r["svlens:dual-edge-clock"] == 1);
        r = rcRules("module t(input logic clk, d, output logic q);\n  always @(posedge clk) q <= d;\nendmodule", "t");
        CHECK(r.count("svlens:dual-edge-clock") == 0);
    }
    SECTION("edge event never tested") {
        auto r = rcRules("module t(input logic clk, rst, d, output logic q);\n"
                         "  always @(posedge clk or posedge rst) q <= d;\nendmodule",
                         "t");
        CHECK(r["svlens:async-reset-unused"] == 1);
        r = rcRules("module t(input logic clk, rst, d, output logic q);\n"
                    "  always @(posedge clk or posedge rst) if (rst) q <= 1'b0; else q <= d;\nendmodule",
                    "t");
        CHECK(r.count("svlens:async-reset-unused") == 0);
    }
    SECTION("non-constant reset value; tied-off nets and parameters are constant") {
        auto r = rcRules("module t(input logic clk, rst_n, rv, d, output logic q);\n"
                         "  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q <= rv; else q <= d;\nendmodule",
                         "t");
        CHECK(r["svlens:async-reset-nonconst"] == 1);
        r = rcRules("module t #(parameter bit P = 1'b1)(input logic clk, rst_n, d, output logic q, p);\n"
                    "  logic rv; assign rv = P ? 1'b0 : 1'b1;\n"
                    "  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q <= rv; else q <= d;\n"
                    "  always_ff @(posedge clk or negedge rst_n) if (!rst_n) p <= P; else p <= d;\nendmodule",
                    "t");
        CHECK(r.count("svlens:async-reset-nonconst") == 0);
    }
    SECTION("async set and reset on one flop") {
        auto r = rcRules("module t(input logic clk, rst_n, set_n, d, output logic q);\n"
                         "  always @(posedge clk or negedge rst_n or negedge set_n)\n"
                         "    if (!rst_n) q <= 1'b0; else if (!set_n) q <= 1'b1; else q <= d;\nendmodule",
                         "t");
        CHECK(r["svlens:async-set-reset"] == 1);
        r = rcRules("module t(input logic clk, rst_n, set_n, d, output logic q);\n"
                    "  always @(posedge clk or negedge rst_n)\n"
                    "    if (!rst_n) q <= 1'b0; else if (!set_n) q <= 1'b1; else q <= d;\nendmodule",
                    "t");
        CHECK(r.count("svlens:async-set-reset") == 0);
        CHECK(r.count("svlens:mixed-sync-async-reset") == 0); // set_n is not a reset
    }
    SECTION("register missing from the reset branch") {
        auto r = rcRules("module t(input logic clk, rst_n, d, output logic q1, q2);\n"
                         "  always_ff @(posedge clk or negedge rst_n)\n"
                         "    if (!rst_n) q1 <= 1'b0; else begin q1 <= d; q2 <= q1; end\nendmodule",
                         "t");
        CHECK(r["svlens:partial-reset"] == 1);
        r = rcRules("module t(input logic clk, rst_n, d, output logic q1, q2);\n"
                    "  always_ff @(posedge clk or negedge rst_n)\n"
                    "    if (!rst_n) begin q1 <= 1'b0; q2 <= 1'b0; end else begin q1 <= d; q2 <= q1; end\n"
                    "endmodule",
                    "t");
        CHECK(r.count("svlens:partial-reset") == 0);
    }
    SECTION("declaration initializer instead of reset") {
        auto r = rcRules("module t(input logic clk, d, output logic q);\n"
                         "  logic r = 1'b0; always @(posedge clk) r <= d; assign q = r;\nendmodule",
                         "t");
        CHECK(r["svlens:flop-init-value"] == 1);
        r = rcRules("module t(input logic clk, rst, d, output logic q);\n"
                    "  logic r; always @(posedge clk) if (rst) r <= 1'b0; else r <= d; assign q = r;\nendmodule",
                    "t");
        CHECK(r.count("svlens:flop-init-value") == 0);
    }
}

TEST_CASE("ResetClockLint: reset usage", "[lint][reset-clock]") {
    SECTION("same reset synchronous and asynchronous") {
        auto r = rcRules("module t(input logic clk, rst_n, d, output logic q1, q2);\n"
                         "  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q1 <= 1'b0; else q1 <= d;\n"
                         "  always_ff @(posedge clk) if (!rst_n) q2 <= 1'b0; else q2 <= d;\nendmodule",
                         "t");
        CHECK(r["svlens:reset-sync-async"] == 1);
    }
    SECTION("primary sync reset mixed with async reset on one flop") {
        auto r = rcRules("module t(input logic clk, arst_n, srst, d, output logic q);\n"
                         "  always_ff @(posedge clk or negedge arst_n)\n"
                         "    if (!arst_n) q <= 1'b0; else if (srst) q <= 1'b0; else q <= d;\nendmodule",
                         "t");
        CHECK(r["svlens:mixed-sync-async-reset"] == 1);
    }
    SECTION("both polarities, inversion-aware") {
        auto r = rcRules("module t(input logic clk, rst, d, output logic q1, q2);\n"
                         "  always_ff @(posedge clk or posedge rst) if (rst) q1 <= 1'b0; else q1 <= d;\n"
                         "  always_ff @(posedge clk or negedge rst) if (!rst) q2 <= 1'b0; else q2 <= d;\nendmodule",
                         "t");
        CHECK(r["svlens:reset-polarity"] == 1);
        r = rcRules("module t(input logic clk, rst, d, output logic q1, q2);\n"
                    "  wire rst_n = ~rst;\n"
                    "  always_ff @(posedge clk or posedge rst) if (rst) q1 <= 1'b0; else q1 <= d;\n"
                    "  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q2 <= 1'b0; else q2 <= d;\n"
                    "endmodule",
                    "t");
        CHECK(r.count("svlens:reset-polarity") == 0);
    }
    SECTION("reset read as data") {
        auto r = rcRules("module t(input logic clk, rst_n, d, output logic q, y);\n"
                         "  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q <= 1'b0; else q <= d;\n"
                         "  assign y = d & rst_n;\nendmodule",
                         "t");
        CHECK(r["svlens:reset-as-data"] == 1);
    }
    SECTION("combinational logic on an async reset; DFT and parameter muxes are transparent") {
        auto r = rcRules(kSync + "module t(input logic clk, rst_n, en, d, output logic q);\n"
                                 "  logic s_n; rsync u(.clk, .arst_n(rst_n), .srst_n(s_n));\n"
                                 "  wire r_n = s_n & en;\n"
                                 "  always_ff @(posedge clk or negedge r_n) if (!r_n) q <= 1'b0; else q <= d;\n"
                                 "endmodule",
                         "t");
        CHECK(r["svlens:reset-comb-logic"] == 1);
        r = rcRules(kSync + "module t #(parameter bit Stub = 0)(input logic clk, rst_n, scan_rst_ni, scanmode,\n"
                            "  input logic d, output logic q);\n"
                            "  logic s_n; rsync u(.clk, .arst_n(rst_n), .srst_n(s_n));\n"
                            "  wire m_n = scanmode ? scan_rst_ni : s_n;\n"
                            "  wire r_n = Stub ? 1'b0 : m_n;\n"
                            "  always_ff @(posedge clk or negedge r_n) if (!r_n) q <= 1'b0; else q <= d;\n"
                            "endmodule",
                    "t");
        CHECK(r.count("svlens:reset-comb-logic") == 0);
        CHECK(r.count("svlens:reset-as-data") == 0);
        CHECK(r.count("svlens:reset-unsynchronized") == 0);
    }
}

TEST_CASE("ResetClockLint: reset synchronization", "[lint][reset-clock]") {
    SECTION("primary reset without synchronizer, per clock domain") {
        auto r = rcRules(kSync + "module t(input logic clk_a, clk_b, arst_n, d, output logic qa, qb);\n"
                                 "  logic ra_n; rsync u(.clk(clk_a), .arst_n, .srst_n(ra_n));\n"
                                 "  always_ff @(posedge clk_a or negedge ra_n) if (!ra_n) qa <= 1'b0; else qa <= d;\n"
                                 "  always_ff @(posedge clk_b or negedge arst_n) if (!arst_n) qb <= 1'b0;\n"
                                 "    else qb <= d;\nendmodule",
                         "t");
        CHECK(r["svlens:reset-unsynchronized"] == 1);
    }
    SECTION("synchronized reset used in another clock domain") {
        auto r = rcRules(kSync + "module t(input logic clk_a, clk_b, arst_n, d, output logic qa, qb);\n"
                                 "  logic ra_n; rsync u(.clk(clk_a), .arst_n, .srst_n(ra_n));\n"
                                 "  always_ff @(posedge clk_a or negedge ra_n) if (!ra_n) qa <= 1'b0; else qa <= d;\n"
                                 "  always_ff @(posedge clk_b or negedge ra_n) if (!ra_n) qb <= 1'b0; else qb <= d;\n"
                                 "endmodule",
                         "t");
        CHECK(r["svlens:reset-clock-domain"] == 1);
        CHECK(r.count("svlens:reset-unsynchronized") == 0);
    }
    SECTION("single-stage synchronizer and logic inside the chain") {
        auto r = rcRules("module s1(input logic clk, arst_n, output logic o_n);\n"
                         "  always_ff @(posedge clk or negedge arst_n) if (!arst_n) o_n <= 1'b0; else o_n <= 1'b1;\n"
                         "endmodule\n"
                         "module t(input logic clk, rst_n, d, output logic q);\n"
                         "  logic r_n; s1 u(.clk, .arst_n(rst_n), .o_n(r_n));\n"
                         "  always_ff @(posedge clk or negedge r_n) if (!r_n) q <= 1'b0; else q <= d;\nendmodule",
                         "t");
        CHECK(r["svlens:reset-sync-stages"] == 1);
        r = rcRules("module sc(input logic clk, arst_n, tm, output logic o_n);\n"
                    "  logic s1;\n"
                    "  always_ff @(posedge clk or negedge arst_n) if (!arst_n) begin s1 <= 1'b0; o_n <= 1'b0; end\n"
                    "    else begin s1 <= 1'b1; o_n <= s1 & ~tm; end\nendmodule\n"
                    "module t(input logic clk, rst_n, tm, d, output logic q);\n"
                    "  logic r_n; sc u(.clk, .arst_n(rst_n), .tm, .o_n(r_n));\n"
                    "  always_ff @(posedge clk or negedge r_n) if (!r_n) q <= 1'b0; else q <= d;\nendmodule",
                    "t");
        CHECK(r["svlens:reset-sync-logic"] == 1);
    }
    SECTION("internally generated reset; concatenated synchronizer is fine") {
        auto r = rcRules("module t(input logic clk, rst_n, sw, d, output logic q);\n"
                         "  logic soft_n;\n"
                         "  always_ff @(posedge clk or negedge rst_n) if (!rst_n) soft_n <= 1'b0; else soft_n <= ~sw;\n"
                         "  always_ff @(posedge clk or negedge soft_n) if (!soft_n) q <= 1'b0; else q <= d;\n"
                         "endmodule",
                         "t");
        CHECK(r["svlens:reset-internal"] == 1);
        r = rcRules("module rs(input logic clk, arst_n, output logic rst_n);\n"
                    "  logic m;\n"
                    "  always_ff @(posedge clk or negedge arst_n) if (!arst_n) {rst_n, m} <= 2'b0;\n"
                    "    else {rst_n, m} <= {m, 1'b1};\nendmodule\n"
                    "module t(input logic clk, rst_n, d, output logic q);\n"
                    "  logic r_n; rs u(.clk, .arst_n(rst_n), .rst_n(r_n));\n"
                    "  always_ff @(posedge clk or negedge r_n) if (!r_n) q <= 1'b0; else q <= d;\nendmodule",
                    "t");
        CHECK(r.empty());
    }
}

TEST_CASE("ResetClockLint: reset-domain crossings", "[lint][reset-clock]") {
    SECTION("unqualified crossing between unrelated resets") {
        auto r = rcRules("module t(input logic clk, rst_a_n, rst_b_n, d, output logic qb);\n"
                         "  logic qa;\n"
                         "  always_ff @(posedge clk or negedge rst_a_n) if (!rst_a_n) qa <= 1'b0; else qa <= d;\n"
                         "  always_ff @(posedge clk or negedge rst_b_n) if (!rst_b_n) qb <= 1'b0; else qb <= qa;\n"
                         "endmodule",
                         "t");
        CHECK(r["svlens:reset-domain-crossing"] == 1);
    }
    SECTION("ordered resets and source-domain qualifiers are safe") {
        auto r = rcRules("module t(input logic clk, rst_a_n, rst_b_n, d, output logic qb, qc);\n"
                         "  logic qa, vld;\n"
                         "  always_ff @(posedge clk or negedge rst_a_n) if (!rst_a_n) begin qa <= 1'b0; vld <= 1'b0;"
                         " end\n    else begin qa <= d; vld <= 1'b1; end\n"
                         "  wire rd_n = rst_b_n & rst_a_n;\n"
                         "  always_ff @(posedge clk or negedge rd_n) if (!rd_n) qb <= 1'b0; else qb <= qa;\n"
                         "  always_ff @(posedge clk or negedge rst_b_n) if (!rst_b_n) qc <= 1'b0;\n"
                         "    else if (vld) qc <= qa;\nendmodule",
                         "t");
        CHECK(r.count("svlens:reset-domain-crossing") == 0);
    }
    SECTION("crossings converging in logic") {
        auto r = rcRules("module t(input logic clk, rst_a_n, rst_b_n, d0, d1, output logic qb);\n"
                         "  logic a0, a1;\n"
                         "  always_ff @(posedge clk or negedge rst_a_n) if (!rst_a_n) begin a0 <= 1'b0; a1 <= 1'b0;"
                         " end\n    else begin a0 <= d0; a1 <= d1; end\n"
                         "  always_ff @(posedge clk or negedge rst_b_n) if (!rst_b_n) qb <= 1'b0; else qb <= a0 ^ a1;\n"
                         "endmodule",
                         "t");
        CHECK(r["svlens:reset-crossing-converge"] == 1);
    }
    SECTION("lone non-reset flop driving an output") {
        auto r = rcRules("module t(input logic clk, rst_n, d, output logic q2);\n"
                         "  logic q1;\n"
                         "  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q1 <= 1'b0; else q1 <= d;\n"
                         "  always_ff @(posedge clk) q2 <= q1;\nendmodule",
                         "t");
        CHECK(r["svlens:reset-domain-crossing"] == 1);
        r = rcRules("module t(input logic clk, rst_n, d, output logic q2);\n"
                    "  logic q1;\n"
                    "  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q1 <= 1'b0; else q1 <= d;\n"
                    "  always_ff @(posedge clk) if (rst_n) q2 <= q1;\nendmodule",
                    "t");
        CHECK(r.count("svlens:reset-domain-crossing") == 0);
    }
}

TEST_CASE("ResetClockLint: clock structure", "[lint][reset-clock]") {
    SECTION("flop-generated clock") {
        auto r = rcRules("module t(input logic clk, rst_n, d, output logic q);\n"
                         "  logic div;\n"
                         "  always_ff @(posedge clk or negedge rst_n) if (!rst_n) div <= 1'b0; else div <= ~div;\n"
                         "  always_ff @(posedge div) q <= d;\nendmodule",
                         "t");
        CHECK(r["svlens:derived-clock"] == 1);
    }
    SECTION("raw clock mux, clock XOR, and plain AND gating") {
        auto r = rcRules("module t(input logic clk_a, clk_b, sel, en, d, output logic q1, q2, q3);\n"
                         "  wire m = sel ? clk_b : clk_a;\n  wire x = clk_a ^ clk_b;\n  wire g = clk_a & en;\n"
                         "  always_ff @(posedge m) q1 <= d;\n  always_ff @(posedge x) q2 <= d;\n"
                         "  always_ff @(posedge g) q3 <= d;\nendmodule",
                         "t");
        CHECK(r["svlens:clock-mux"] == 1);
        CHECK(r["svlens:clock-converge"] == 1);
        CHECK(r["svlens:clock-gating-no-icg"] == 1);
    }
    SECTION("latch ICG and glitch-free clock switch are accepted") {
        auto r = rcRules("module t(input logic clk_a, clk_b, sel, en, rst_n, d, output logic q1, q2);\n"
                         "  logic en_l, ena1, ena2, enb1, enb2;\n"
                         "  always_latch if (!clk_a) en_l = en;\n  wire g = clk_a & en_l;\n"
                         "  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) ena1 <= 1'b1;\n"
                         "    else ena1 <= ~sel & ~enb2;\n"
                         "  always_ff @(negedge clk_a or negedge rst_n) if (!rst_n) ena2 <= 1'b1; else ena2 <= ena1;\n"
                         "  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) enb1 <= 1'b0;\n"
                         "    else enb1 <= sel & ~ena2;\n"
                         "  always_ff @(negedge clk_b or negedge rst_n) if (!rst_n) enb2 <= 1'b0; else enb2 <= enb1;\n"
                         "  wire sw = (clk_a & ena2) | (clk_b & enb2);\n"
                         "  always_ff @(posedge g) q1 <= d;\n  always_ff @(posedge sw) q2 <= d;\nendmodule",
                         "t");
        CHECK(r.count("svlens:clock-gating-no-icg") == 0);
        CHECK(r.count("svlens:clock-converge") == 0);
        CHECK(r.count("svlens:clock-mux") == 0);
        CHECK(r.count("svlens:clock-as-data") == 0);
    }
    SECTION("clock read as data and clock used as reset") {
        auto r = rcRules("module t(input logic clk_a, clk_b, rst_n, d, output logic qa, qb);\n"
                         "  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) qa <= 1'b0; else qa <= d ^ clk_a;\n"
                         "  always_ff @(posedge clk_b or negedge clk_a) if (!clk_a) qb <= 1'b0; else qb <= d;\n"
                         "endmodule",
                         "t");
        CHECK(r["svlens:clock-as-data"] == 1);
        CHECK(r["svlens:clock-as-reset"] == 1);
    }
}

TEST_CASE("ResetClockLint: false-positive regressions", "[lint][reset-clock]") {
    SECTION("reset names are matched by word: burst/first are not resets") {
        auto r = rcRules(kSync + "module t(input logic clk, arst_n, burst_start, first_beat, input logic [3:0] d,\n"
                                 "         output logic [3:0] cnt, output logic v);\n"
                                 "  logic srst_n; rsync u(.clk, .arst_n, .srst_n);\n"
                                 "  always_ff @(posedge clk or negedge srst_n)\n"
                                 "    if (!srst_n) cnt <= '0; else if (burst_start) cnt <= '0; else cnt <= cnt + d;\n"
                                 "  always_ff @(posedge clk or negedge srst_n)\n"
                                 "    if (!srst_n) v <= '0; else if (first_beat) v <= 1'b1; else v <= 1'b0;\n"
                                 "endmodule",
                         "t");
        CHECK(r.count("svlens:mixed-sync-async-reset") == 0);
        r = rcRules(kSync + "module t(input logic clk, arst_n, sw_rst, d, output logic q);\n"
                            "  logic srst_n; rsync u(.clk, .arst_n, .srst_n);\n"
                            "  always_ff @(posedge clk or negedge srst_n)\n"
                            "    if (!srst_n) q <= 1'b0; else if (sw_rst) q <= 1'b0; else q <= d;\nendmodule",
                    "t");
        CHECK(r["svlens:mixed-sync-async-reset"] == 1);
    }
    SECTION("inverted DFT select picks the true arm in functional mode") {
        const std::string body = "  logic srst_n; rsync u(.clk, .arst_n, .srst_n);\n"
                                 "  always_ff @(posedge c or negedge srst_n) if (!srst_n) q <= 0; else q <= d;\n"
                                 "endmodule";
        auto r = rcRules(kSync +
                             "module t(input logic clk, tck, scan_mode, arst_n, d, output logic q);\n"
                             "  wire c = !scan_mode ? clk : tck;\n" +
                             body,
                         "t");
        CHECK(r.count("svlens:reset-clock-domain") == 0);
        r = rcRules(kSync +
                        "module t(input logic clk, tck, scan_mode, arst_n, d, output logic q);\n"
                        "  wire c = scan_mode ? tck : clk;\n" +
                        body,
                    "t");
        CHECK(r.count("svlens:reset-clock-domain") == 0);
    }
    SECTION("constant-expression tie-off is a constant reset value") {
        auto r = rcRules(kSync + "module sub(input logic clk, rst_ni, input logic [3:0] rv, d, output logic [3:0] q);\n"
                                 "  always_ff @(posedge clk or negedge rst_ni) if (!rst_ni) q <= rv; else q <= d;\n"
                                 "endmodule\n"
                                 "module t(input logic clk, arst_n, input logic [3:0] d, output logic [3:0] p);\n"
                                 "  logic srst_n; rsync u(.clk, .arst_n, .srst_n);\n"
                                 "  localparam logic [3:0] P = 4'h3;\n"
                                 "  sub u2(.clk, .rst_ni(srst_n), .rv(P + 4'd1), .d, .q(p));\nendmodule",
                         "t");
        CHECK(r.count("svlens:async-reset-nonconst") == 0);
    }
    SECTION("reset exported through a reset-named output is not data; inverted status read is") {
        auto r = rcRules(kSync + "module t(input logic clk, arst_n, por_ok, d, output logic q, sub_rst_no);\n"
                                 "  logic srst_n; rsync u(.clk, .arst_n, .srst_n);\n"
                                 "  assign sub_rst_no = srst_n & por_ok;\n"
                                 "  always_ff @(posedge clk or negedge srst_n) if (!srst_n) q <= 0; else q <= d;\n"
                                 "endmodule",
                         "t");
        CHECK(r.count("svlens:reset-as-data") == 0);
        r = rcRules("module t(input logic clk, rst_n, d, output logic q, rst_n_o, busy);\n"
                    "  logic s1, s2;\n"
                    "  always_ff @(posedge clk or negedge rst_n)\n"
                    "    if (!rst_n) begin s1 <= 0; s2 <= 0; end else begin s1 <= 1; s2 <= s1; end\n"
                    "  always_ff @(posedge clk or negedge s2) if (!s2) q <= 1'b0; else q <= d;\n"
                    "  assign rst_n_o = s2;\n  assign busy = !s2;\nendmodule",
                    "t");
        CHECK(r["svlens:reset-as-data"] == 1);
    }
    SECTION("registered reset stretcher on a synchronized reset is not an internal reset") {
        auto r =
            rcRules(kSync + "module t(input logic clk, arst_n, d, output logic q);\n"
                            "  logic srst_n, rst_out_n; logic [3:0] cnt;\n"
                            "  rsync u(.clk, .arst_n, .srst_n);\n"
                            "  always_ff @(posedge clk or negedge srst_n)\n"
                            "    if (!srst_n) begin cnt <= '0; rst_out_n <= 1'b0; end\n"
                            "    else begin if (cnt != 4'hF) cnt <= cnt + 1'b1; rst_out_n <= (cnt == 4'hF); end\n"
                            "  always_ff @(posedge clk or negedge rst_out_n) if (!rst_out_n) q <= 0; else q <= d;\n"
                            "endmodule",
                    "t");
        CHECK(r.count("svlens:reset-internal") == 0);
        CHECK(r.count("svlens:reset-sync-stages") == 0);
        CHECK(r.count("svlens:reset-sync-logic") == 0);
    }
    SECTION("unbased and combined reset tests are recognized") {
        for (const char* cond : {"rst_n === '0", "rst_n == '0", "!rst_n || !por_n", "~(rst_n & por_n)"}) {
            const std::string events = std::string(cond).find("por_n") != std::string::npos
                                           ? "negedge rst_n or negedge por_n"
                                           : "negedge rst_n";
            auto r = rcRules("module t(input logic clk, rst_n, por_n, d, output logic q);\n"
                             "  always_ff @(posedge clk or " +
                                 events + ")\n    if (" + cond + ") q <= 1'b0; else q <= d;\nendmodule",
                             "t");
            INFO(cond);
            CHECK(r.count("svlens:async-reset-unused") == 0);
            CHECK(r.count("svlens:async-set-reset") == 0);
        }
    }
    SECTION("two async clears to the same value are not a set/reset pair") {
        auto r = rcRules("module t(input logic clk, por_n, rst_n, d, output logic q);\n"
                         "  always_ff @(posedge clk or negedge por_n or negedge rst_n)\n"
                         "    if (!por_n) q <= 1'b0; else if (!rst_n) q <= 1'b0; else q <= d;\nendmodule",
                         "t");
        CHECK(r.count("svlens:async-set-reset") == 0);
    }
    SECTION("a defect in a replicated module is reported once") {
        auto r = rcRules("module sub(input logic clk, rst, d, output logic q);\n"
                         "  always @(posedge clk or posedge rst) q <= d;\nendmodule\n"
                         "module t(input logic clk, rst, input logic [7:0] d, output logic [7:0] q);\n"
                         "  for (genvar i = 0; i < 8; i++) begin : g sub u(.clk, .rst, .d(d[i]), .q(q[i])); end\n"
                         "endmodule",
                         "t");
        CHECK(r["svlens:async-reset-unused"] == 1);
    }
}

TEST_CASE("ResetClockLint: missed-case regressions", "[lint][reset-clock]") {
    SECTION("crossing from a combinational child reset into its parent domain") {
        auto r = rcRules(kSync + "module t(input logic clk, arst_n, sw_rst_n, d, output logic q, p);\n"
                                 "  logic ra, rb, a, b;\n"
                                 "  wire comb_b = arst_n & sw_rst_n;\n"
                                 "  rsync ua(.clk(clk), .arst_n(arst_n), .srst_n(ra));\n"
                                 "  rsync ub(.clk(clk), .arst_n(comb_b), .srst_n(rb));\n"
                                 "  always_ff @(posedge clk or negedge ra) if (!ra) a <= 0; else a <= d;\n"
                                 "  always_ff @(posedge clk or negedge rb) if (!rb) q <= 0; else q <= a;\n"
                                 "  always_ff @(posedge clk or negedge rb) if (!rb) b <= 0; else b <= d;\n"
                                 "  always_ff @(posedge clk or negedge ra) if (!ra) p <= 0; else p <= b;\n"
                                 "endmodule",
                         "t");
        CHECK(r["svlens:reset-domain-crossing"] == 1); // b -> p only; a -> q is ordered
    }
    SECTION("iff clock enable keeps the flop") {
        auto r = rcRules("module t(input logic clk, rst_n, en, d, output logic q, p);\n"
                         "  always_ff @(posedge clk iff en or negedge rst_n) if (!rst_n) q <= 1'b0; else q <= d;\n"
                         "  always @(posedge clk iff en or negedge clk) p <= d;\nendmodule",
                         "t");
        CHECK(r["svlens:reset-unsynchronized"] == 1);
        CHECK(r["svlens:dual-edge-clock"] == 1);
    }
    SECTION("DFT names are words, and a register is judged by what it loads") {
        auto r = rcRules("module t(input logic clk_a, clk_b, latest_sel, d, output logic q);\n"
                         "  wire c = latest_sel ? clk_a : clk_b;\n  always_ff @(posedge c) q <= d;\nendmodule",
                         "t");
        CHECK(r["svlens:clock-mux"] == 1);
        r = rcRules("module t(input logic clk_a, clk_b, mode, d, output logic q);\n"
                    "  logic test_q; always_ff @(posedge clk_a) test_q <= mode;\n"
                    "  wire c = test_q ? clk_b : clk_a;\n  always_ff @(posedge c) q <= d;\nendmodule",
                    "t");
        CHECK(r["svlens:clock-mux"] == 1);
        r = rcRules("module t(input logic clk, attest_rst_n, d, output logic q);\n"
                    "  always_ff @(posedge clk or negedge attest_rst_n) if (!attest_rst_n) q <= 0; else q <= d;\n"
                    "endmodule",
                    "t");
        CHECK(r["svlens:reset-unsynchronized"] == 1);
    }
    SECTION("clock and reset through a modport") {
        auto r =
            rcRules("interface cr_if(input logic clk, input logic rst_n); logic v;\n"
                    "  modport m(input clk, rst_n, output v); endinterface\n"
                    "module sub(cr_if.m cr, input logic d);\n"
                    "  always_ff @(posedge cr.clk or negedge cr.rst_n) if (!cr.rst_n) cr.v <= 1'b0; else cr.v <= d;\n"
                    "endmodule\n"
                    "module t(input logic clk, rst_n, d, output logic q);\n"
                    "  cr_if cr(clk, rst_n);\n  sub u(.cr(cr), .d(d));\n  assign q = cr.v;\nendmodule",
                    "t");
        CHECK(r["svlens:reset-unsynchronized"] == 1);
    }
    SECTION("partial reset of a vector") {
        auto r = rcRules("module t(input logic clk, rst_n, input logic [7:0] d, output logic [7:0] q);\n"
                         "  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q[3:0] <= '0; else q <= d;\n"
                         "endmodule",
                         "t");
        CHECK(r["svlens:partial-reset"] == 1);
        r = rcRules("module t(input logic clk, rst_n, input logic [7:0] d, output logic [7:0] q);\n"
                    "  always_ff @(posedge clk or negedge rst_n)\n"
                    "    if (!rst_n) begin q[3:0] <= '0; q[7:4] <= '1; end else q <= d;\nendmodule",
                    "t");
        CHECK(r.count("svlens:partial-reset") == 0);
    }
}

TEST_CASE("ResetClockLint: clean design raises no reset/clock structure rule", "[lint][reset-clock]") {
    auto r =
        rcRules(kSync + "module t(input logic clk, arst_n, en, d, output logic q, p);\n"
                        "  logic srst_n, a;\n"
                        "  rsync u(.clk, .arst_n, .srst_n);\n"
                        "  always_ff @(posedge clk or negedge srst_n) if (!srst_n) a <= 1'b0; else if (en) a <= d;\n"
                        "  always_ff @(posedge clk or negedge srst_n) if (!srst_n) q <= 1'b0; else q <= a;\n"
                        "  always_ff @(posedge clk or negedge srst_n) if (!srst_n) p <= 1'b1; else p <= ~a;\n"
                        "endmodule",
                "t");
    for (const char* rule :
         {"svlens:reset-sync-async", "svlens:reset-clock-domain", "svlens:reset-sync-stages", "svlens:reset-sync-logic",
          "svlens:reset-internal", "svlens:reset-crossing-converge", "svlens:reset-domain-crossing",
          "svlens:derived-clock", "svlens:clock-as-reset", "svlens:reset-unsynchronized", "svlens:reset-as-data",
          "svlens:mixed-sync-async-reset", "svlens:partial-reset"}) {
        INFO(rule);
        CHECK(r.count(rule) == 0);
    }
}
