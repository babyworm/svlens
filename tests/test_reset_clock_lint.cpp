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
