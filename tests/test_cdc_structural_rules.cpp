// Structural CDC rules driven by SpyGlass-style fault injection: logic in
// front of synchronizers (Ac_glitch01/02/03), qualified bundled data
// (Ac_unsync02 control), fast-to-slow pulses (Ac_cdc01a), synchronized
// signal convergence (Ac_conv03), combinational clocks (Ac_cdc05), and clock
// setup (Ac_cdc10 for Clock_info01, Clock_info03a). Each rule has a positive and a
// negative design.
#include <catch2/catch_test_macros.hpp>

#include "CdcRunnerUtils.h"
#include "CompilationSession.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct CdcRun {
    sv_cdccheck::AnalysisResult result;

    int count(const std::string& rule, sv_cdccheck::ViolationCategory category) const {
        int n = 0;
        for (const auto& c : result.crossings)
            n += c.rule == rule && c.category == category;
        return n;
    }
    int count(const std::string& rule) const {
        int n = 0;
        for (const auto& c : result.crossings)
            n += c.rule == rule;
        return n;
    }
    const sv_cdccheck::CrossingReport* find(const std::string& source, const std::string& dest) const {
        for (const auto& c : result.crossings)
            if (c.source_signal == source && c.dest_signal == dest)
                return &c;
        return nullptr;
    }
};

CdcRun runCdc(const std::string& name, const std::string& top, const std::string& source, const std::string& sdc = {}) {
    const auto dir = fs::temp_directory_path() / "svlens_cdc_structural_rules";
    fs::create_directories(dir);
    const auto sv = dir / (name + ".sv");
    std::ofstream(sv) << source;
    cdccli::CdcCliOptions opts;
    opts.topModule = top;
    opts.quiet = true;
    if (!sdc.empty()) {
        const auto sdcPath = dir / (name + ".sdc");
        std::ofstream(sdcPath) << sdc;
        opts.sdcFile = sdcPath.string();
    }
    connect::CompilationSession session;
    std::vector<std::string> args = {"test", "--top", top, sv.string()};
    std::string error;
    REQUIRE(session.compile(args, &error));
    return CdcRun{cdccli::analyzeCdcCompilation(session.compilation(), opts)};
}

const std::string kSync2 = R"(
module sync2(input logic clk, rst_n, d, output logic q);
  logic m;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) {q,m} <= 2'b0; else {q,m} <= {m,d};
endmodule
)";

const std::string kAsyncAB = "create_clock -name clk_a -period 10 [get_ports clk_a]\n"
                             "create_clock -name clk_b -period 13 [get_ports clk_b]\n"
                             "set_clock_groups -asynchronous -group {clk_a} -group {clk_b}\n";

using Category = sv_cdccheck::ViolationCategory;

} // namespace

TEST_CASE("CDC structural: logic in a port expression before a synchronizer is Ac_cdc02", "[cdc][structural][glitch]") {
    const auto bad = runCdc("glitch01_bad", "top", kSync2 + R"(
module top(input logic clk_a, clk_b, rst_n, x, en, output logic z);
  logic xa, eb;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) xa <= 1'b0; else xa <= x;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) eb <= 1'b0; else eb <= en;
  sync2 u_s(.clk(clk_b), .rst_n, .d(xa & eb), .q(z));
endmodule
)");
    CHECK(bad.count("Ac_cdc02", Category::Caution) == 1);

    const auto good = runCdc("glitch01_ok", "top", kSync2 + R"(
module top(input logic clk_a, clk_b, rst_n, x, en, output logic z);
  logic xa, eb, xb;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) xa <= 1'b0; else xa <= x;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) eb <= 1'b0; else eb <= en;
  sync2 u_s(.clk(clk_b), .rst_n, .d(xa), .q(xb));
  assign z = xb & eb;
endmodule
)");
    CHECK(good.count("Ac_cdc02") == 0);
    CHECK(good.count("Ac_cdc01", Category::Info) == 1);
}

TEST_CASE("CDC structural: a pure concatenation before a synchronizer is wiring, not logic",
          "[cdc][structural][glitch]") {
    const auto run = runCdc("concat_ok", "top", R"(
module top(input logic clk_a, clk_b, rst_n, d, output logic [1:0] q);
  logic a_q; logic [1:0] w, s1;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a_q <= 1'b0; else a_q <= d;
  assign w = {1'b0, a_q};
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {q, s1} <= '0; else {q, s1} <= {s1, w};
endmodule
)");
    CHECK(run.count("Ac_cdc02") == 0);
    CHECK(run.count("Ac_cdc01", Category::Info) == 1);
}

TEST_CASE("CDC structural: merging two source domains into one synchronizer is Ac_glitch02",
          "[cdc][structural][glitch]") {
    const auto bad = runCdc("glitch02_bad", "top", kSync2 + R"(
module top(input logic clk_a, clk_b, clk_c, rst_n, x, y, output logic z);
  logic xa, yc;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) xa <= 1'b0; else xa <= x;
  always_ff @(posedge clk_c or negedge rst_n) if (!rst_n) yc <= 1'b0; else yc <= y;
  sync2 u_s(.clk(clk_b), .rst_n, .d(xa | yc), .q(z));
endmodule
)");
    CHECK(bad.count("Ac_glitch02", Category::Caution) == 2);

    // Same-domain logic before the synchronizer stays Ac_cdc02 (Ac_glitch03).
    const auto same = runCdc("glitch03_bad", "top", kSync2 + R"(
module top(input logic clk_a, clk_b, rst_n, x, y, output logic z);
  logic xa, ya;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) {xa,ya} <= '0; else {xa,ya} <= {x,y};
  sync2 u_s(.clk(clk_b), .rst_n, .d(xa ^ ya), .q(z));
endmodule
)");
    CHECK(same.count("Ac_glitch02") == 0);
    CHECK(same.count("Ac_cdc02", Category::Caution) == 2);
}

TEST_CASE("CDC structural: bus captured under a synchronized enable is a qualified transfer",
          "[cdc][structural][mcp]") {
    const auto good = runCdc("mcp_ok", "top", R"(
module top(input logic clk_a, clk_b, rst_n, input logic [7:0] din, input logic vld_a,
           output logic [7:0] dout);
  logic [7:0] ra; logic va, v1, v2;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) begin ra <= '0; va <= 1'b0; end
    else begin va <= vld_a; if (vld_a) ra <= din; end
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {v2,v1} <= '0; else {v2,v1} <= {v1,va};
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) dout <= '0; else if (v2) dout <= ra;
endmodule
)",
                             kAsyncAB);
    const auto* data = good.find("top.ra", "top.dout");
    REQUIRE(data);
    CHECK(data->category == Category::Info);
    CHECK(data->sync_type == sv_cdccheck::SyncType::MuxSync);
    CHECK(good.result.violation_count() == 0);

    // Qualifying with the metastable first stage is not a synchronized enable.
    const auto bad = runCdc("mcp_bad", "top", R"(
module top(input logic clk_a, clk_b, rst_n, input logic [7:0] din, input logic vld_a,
           output logic [7:0] dout);
  logic [7:0] ra; logic va, v1, v2;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) begin ra <= '0; va <= 1'b0; end
    else begin va <= vld_a; if (vld_a) ra <= din; end
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {v2,v1} <= '0; else {v2,v1} <= {v1,va};
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) dout <= '0; else if (v1) dout <= ra;
endmodule
)",
                            kAsyncAB);
    const auto* raw = bad.find("top.ra", "top.dout");
    REQUIRE(raw);
    CHECK(raw->category == Category::Violation);
}

TEST_CASE("CDC structural: a one-cycle pulse from a faster async clock is Ac_cdc01a", "[cdc][structural][pulse]") {
    const std::string sdc = "create_clock -name clk_a -period 2 [get_ports clk_a]\n"
                            "create_clock -name clk_b -period 10 [get_ports clk_b]\n"
                            "set_clock_groups -asynchronous -group {clk_a} -group {clk_b}\n";
    const auto bad = runCdc("pulse_bad", "top", kSync2 + R"(
module top(input logic clk_a, clk_b, rst_n, ev, output logic ev_b);
  logic pa;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) pa <= 1'b0; else pa <= ev;
  sync2 u_s(.clk(clk_b), .rst_n, .d(pa), .q(ev_b));
endmodule
)",
                            sdc);
    CHECK(bad.count("Ac_cdc01a", Category::Caution) == 1);

    const auto toggle = runCdc("pulse_ok", "top", kSync2 + R"(
module top(input logic clk_a, clk_b, rst_n, ev, output logic ev_b);
  logic ta, tb, tb_q;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) ta <= 1'b0; else if (ev) ta <= ~ta;
  sync2 u_s(.clk(clk_b), .rst_n, .d(ta), .q(tb));
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) tb_q <= 1'b0; else tb_q <= tb;
  assign ev_b = tb ^ tb_q;
endmodule
)",
                               sdc);
    CHECK(toggle.count("Ac_cdc01a") == 0);

    // Without SDC periods the clock ratio is unknown: no pulse finding.
    const auto noPeriods = runCdc("pulse_noperiod", "top", kSync2 + R"(
module top(input logic clk_a, clk_b, rst_n, ev, output logic ev_b);
  logic pa;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) pa <= 1'b0; else pa <= ev;
  sync2 u_s(.clk(clk_b), .rst_n, .d(pa), .q(ev_b));
endmodule
)");
    CHECK(noPeriods.count("Ac_cdc01a") == 0);
}

TEST_CASE("CDC structural: synchronized signals from two source domains converging is Ac_conv03",
          "[cdc][structural][conv]") {
    const auto bad = runCdc("conv_bad", "top", kSync2 + R"(
module top(input logic clk_a, clk_b, clk_c, rst_n, x, y, output logic z);
  logic xa, yc, xb, yb;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) xa <= 1'b0; else xa <= x;
  always_ff @(posedge clk_c or negedge rst_n) if (!rst_n) yc <= 1'b0; else yc <= y;
  sync2 u_x(.clk(clk_b), .rst_n, .d(xa), .q(xb));
  sync2 u_y(.clk(clk_b), .rst_n, .d(yc), .q(yb));
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) z <= 1'b0; else z <= xb | yb;
endmodule
)");
    CHECK(bad.count("Ac_conv03", Category::Caution) == 2);

    // Two synchronized bits from the SAME source domain are Ac_cdc03 territory.
    const auto sameDomain = runCdc("conv_same", "top", kSync2 + R"(
module top(input logic clk_a, clk_b, rst_n, x, y, output logic z);
  logic xa, ya, xb, yb;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) {xa,ya} <= '0; else {xa,ya} <= {x,y};
  sync2 u_x(.clk(clk_b), .rst_n, .d(xa), .q(xb));
  sync2 u_y(.clk(clk_b), .rst_n, .d(ya), .q(yb));
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) z <= 1'b0; else z <= xb | yb;
endmodule
)");
    CHECK(sameDomain.count("Ac_conv03") == 0);
}

TEST_CASE("CDC structural: comb-driven clocks with non-clock names are Ac_cdc05", "[cdc][structural][clock]") {
    const auto mux = runCdc("clkmux_bad", "top", R"(
module top(input logic clk_a, clk_b, sel, rst_n, x, output logic z);
  logic mclk;
  assign mclk = sel ? clk_b : clk_a;
  always_ff @(posedge mclk or negedge rst_n) if (!rst_n) z <= 1'b0; else z <= x;
endmodule
)");
    CHECK(mux.count("Ac_cdc05", Category::Violation) == 1);

    const auto converge = runCdc("clkxor_bad", "top", R"(
module top(input logic clk_a, input logic clk_b, input logic d, output logic q);
  wire gclk = clk_a ^ clk_b;
  always @(posedge gclk) q <= d;
endmodule
)");
    CHECK(converge.count("Ac_cdc05", Category::Violation) == 1);

    const auto icg = runCdc("clkicg_ok", "top", R"(
module top(input logic clk_a, en, rst_n, x, output logic z);
  logic en_l, gclk;
  always_latch if (!clk_a) en_l = en;
  assign gclk = clk_a & en_l;
  always_ff @(posedge gclk or negedge rst_n) if (!rst_n) z <= 1'b0; else z <= x;
endmodule
)");
    CHECK(icg.count("Ac_cdc05") == 0);

    const auto gate = runCdc("clkand_bad", "top", R"(
module top(input logic clk_a, en, rst_n, x, output logic z);
  logic gclk;
  assign gclk = clk_a & en;
  always_ff @(posedge gclk or negedge rst_n) if (!rst_n) z <= 1'b0; else z <= x;
endmodule
)");
    CHECK(gate.count("Ac_cdc05", Category::Violation) == 1);
}

TEST_CASE("CDC structural: undeclared divided clocks and unconstrained clock ports", "[cdc][structural][clock]") {
    const auto divided = runCdc("clkdiv_bad", "top", R"(
module top(input logic clk_a, rst_n, x, output logic z);
  logic div;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) div <= 1'b0; else div <= ~div;
  always_ff @(posedge div or negedge rst_n) if (!rst_n) z <= 1'b0; else z <= x;
endmodule
)");
    CHECK(divided.count("Ac_cdc10", Category::Caution) == 1);

    const auto enable = runCdc("clkdiv_ok", "top", R"(
module top(input logic clk_a, rst_n, x, output logic z);
  logic div;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) div <= 1'b0; else div <= ~div;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) z <= 1'b0; else if (div) z <= x;
endmodule
)");
    CHECK(enable.count("Ac_cdc10") == 0);

    const std::string twoClocks = R"(
module top(input logic clk_a, clk_b, rst_n, x, output logic za, zb);
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) za <= 1'b0; else za <= x;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) zb <= 1'b0; else zb <= x;
endmodule
)";
    const auto missing =
        runCdc("noclk_bad", "top", twoClocks, "create_clock -name clk_a -period 10 [get_ports clk_a]\n");
    CHECK(missing.count("Clock_info03a", Category::Caution) == 1);

    const auto declared = runCdc("noclk_ok", "top", twoClocks, kAsyncAB);
    CHECK(declared.count("Clock_info03a") == 0);

    // Without an SDC there is no constraint set to be incomplete.
    const auto noSdc = runCdc("noclk_nosdc", "top", twoClocks);
    CHECK(noSdc.count("Clock_info03a") == 0);
}

TEST_CASE("CDC structural: struct members and generate-block drivers are followed", "[cdc][structural][connectivity]") {
    const auto run = runCdc("struct_gen", "top", R"(
typedef struct packed { logic en; logic [3:0] val; } cfg_t;
module sub(input logic clk, rst_n, input cfg_t cfg_i, output logic q);
  logic s1;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) {q,s1} <= '0; else {q,s1} <= {s1, cfg_i.en};
endmodule
module top #(parameter bit Gate = 1) (input logic clk_a, clk_b, rst_n, d, e, output logic q0, q1);
  cfg_t cfg_q; logic src_q, mid, s1;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) cfg_q <= '0; else cfg_q.en <= d;
  sub u_sub(.clk(clk_b), .rst_n, .cfg_i(cfg_q), .q(q0));
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) src_q <= 1'b0; else src_q <= e;
  if (Gate) begin : g_gate
    assign mid = src_q & d;
  end
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {q1,s1} <= '0; else {q1,s1} <= {s1, mid};
endmodule
)");
    const auto* field = run.find("top.cfg_q.en", "top.u_sub.s1");
    REQUIRE(field);
    CHECK(field->sync_type == sv_cdccheck::SyncType::TwoFF);
    const auto* gen = run.find("top.src_q", "top.s1");
    REQUIRE(gen);
    CHECK(gen->rule == "Ac_cdc02");
}

// Regressions from the adversarial review of the structural rules.

TEST_CASE("CDC structural review: synced bits stored side by side do not converge", "[cdc][structural][conv]") {
    const auto run = runCdc("conv03_concat", "top", kSync2 + R"(
module top(input logic clk_a, clk_b, clk_c, rst_n, x, y, output logic [1:0] st);
  logic xa, yc, xb, yb;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) xa <= 0; else xa <= x;
  always_ff @(posedge clk_c or negedge rst_n) if (!rst_n) yc <= 0; else yc <= y;
  sync2 u_x(.clk(clk_b), .rst_n, .d(xa), .q(xb));
  sync2 u_y(.clk(clk_b), .rst_n, .d(yc), .q(yb));
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) st <= 0; else st <= {xb, yb};
endmodule
)");
    CHECK(run.count("Ac_conv03") == 0);
    CHECK(run.count("Ac_cdc01", Category::Info) == 2);
}

TEST_CASE("CDC structural review: a toggle written through a wire is not Ac_cdc01a", "[cdc][structural][pulse]") {
    const std::string fastSlow = "create_clock -name clk_a -period 2 [get_ports clk_a]\n"
                                 "create_clock -name clk_b -period 10 [get_ports clk_b]\n"
                                 "set_clock_groups -asynchronous -group {clk_a} -group {clk_b}\n";
    const auto toggle = runCdc("pulse_toggle_wire", "top", R"(
module top(input logic clk_a, clk_b, rst_n, ev, output logic q);
  logic tgl, s1; wire nxt = tgl ^ ev;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) tgl <= 0; else tgl <= nxt;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {q,s1} <= 0; else {q,s1} <= {s1,tgl};
endmodule
)",
                               fastSlow);
    CHECK(toggle.count("Ac_cdc01a") == 0);
    CHECK(toggle.count("Ac_cdc01", Category::Info) == 1);
}

TEST_CASE("CDC structural review: an SDC-declared divider is not Ac_cdc10", "[cdc][structural][clock]") {
    const std::string rtl = R"(
module top(input logic clk, rst_n, d, output logic q);
  logic div;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) div <= 0; else div <= ~div;
  always_ff @(posedge div or negedge rst_n) if (!rst_n) q <= 0; else q <= d;
endmodule
)";
    CHECK(runCdc("div_undeclared", "top", rtl).count("Ac_cdc10") == 1);
    for (const std::string target : {"[get_pins div_reg/Q]", "[get_nets div]", "top.div"}) {
        INFO(target);
        const auto run = runCdc("div_declared", "top", rtl,
                                "create_clock -name clk -period 10 [get_ports clk]\n"
                                "create_generated_clock -name div -source [get_ports clk] -divide_by 2 " +
                                    target + "\n");
        CHECK(run.count("Ac_cdc10") == 0);
        for (const auto& domain : run.result.clock_db.domains)
            CHECK(domain->canonical_name != "div_div2");
    }
}

TEST_CASE("CDC structural review: glitch-safe and constant-select clocks with plain names",
          "[cdc][structural][clock]") {
    // Falling-edge enable gate on a clock whose name does not look like one.
    const auto negGate = runCdc("negedge_gate_plain", "top", R"(
module top(input logic c, rst_n, en, d, output logic q);
  logic en_n, g;
  always_ff @(negedge c) en_n <= en;
  assign g = c & en_n;
  always_ff @(posedge g or negedge rst_n) if (!rst_n) q <= 0; else q <= d;
endmodule
)");
    CHECK(negGate.count("Ac_cdc05") == 0);
    // A clock mux whose select is a localparam is a buffer.
    const auto constSel = runCdc("const_sel_clock", "top", R"(
module top(input logic c, rst_n, d, output logic q);
  localparam bit USE_INV = 1'b0;
  wire g = USE_INV ? ~c : c;
  always_ff @(posedge g or negedge rst_n) if (!rst_n) q <= 0; else q <= d;
endmodule
)");
    CHECK(constSel.count("Ac_cdc05") == 0);
    // Same mux with a runtime select is still a hazard.
    const auto liveSel = runCdc("live_sel_clock", "top", R"(
module top(input logic c, c2, s, rst_n, d, output logic q);
  wire g = s ? c2 : c;
  always_ff @(posedge g or negedge rst_n) if (!rst_n) q <= 0; else q <= d;
endmodule
)");
    CHECK(liveSel.count("Ac_cdc05") >= 1);
}

TEST_CASE("CDC structural review: separate bits from different domains are not Ac_glitch02",
          "[cdc][structural][glitch]") {
    const auto run = runCdc("glitch02_bits", "top", R"(
module s2w (input logic clk, rst_n, input logic [1:0] d, output logic [1:0] q);
  logic [1:0] m;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) begin q<=0; m<=0; end else begin m <= d; q <= m; end
endmodule
module top (input logic clk_a, clk_b, clk_c, rst_n, x, y, output logic [1:0] o);
  logic a1, a2, c1, c2;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) {a1,a2} <= 0; else {a1,a2} <= {x,y};
  always_ff @(posedge clk_c or negedge rst_n) if (!rst_n) {c1,c2} <= 0; else {c1,c2} <= {x,y};
  s2w u(.clk(clk_b), .rst_n, .d({a1 & a2, c1 & c2}), .q(o));
endmodule
)");
    CHECK(run.count("Ac_glitch02") == 0);
    CHECK(run.count("Ac_cdc02") == 4);
}

TEST_CASE("CDC structural review: Clock_info03a does not depend on the clock port name", "[cdc][structural][clock]") {
    const auto run = runCdc("clock_info03a_plain", "top", R"(
module top(input logic clk, clk2, rst_n, d, output logic q, q2);
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q <= 0; else q <= d;
  always_ff @(posedge clk2 or negedge rst_n) if (!rst_n) q2 <= 0; else q2 <= d;
endmodule
)",
                            "create_clock -name clk -period 10 [get_ports clk]\n");
    CHECK(run.count("Clock_info03a") == 1);
}

TEST_CASE("CDC structural: data inputs without set_input_delay are Setup_port01", "[cdc][structural][setup]") {
    const std::string design = R"(
module leaf(input logic clk, rst_n, d, output logic q);
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q <= 1'b0; else q <= d;
endmodule
module top(input logic clk_a, rst_n, din, sub_in, unused_in, output logic q, qs);
  logic mid;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) q <= 1'b0; else q <= din;
  assign mid = ~sub_in;
  leaf u_leaf(.clk(clk_a), .rst_n(rst_n), .d(mid), .q(qs));
endmodule
)";
    const std::string clockOnly = "create_clock -name clk_a -period 10 [get_ports clk_a]\n";
    const auto bad = runCdc("setup_port01_bad", "top", design, clockOnly);
    // din (direct) and sub_in (through an assign and a child port); never the
    // clock, the reset, or an input that reaches no flop.
    CHECK(bad.count("Setup_port01", Category::Info) == 2);
    CHECK(bad.find("din", "top.q") != nullptr);

    const auto good = runCdc("setup_port01_good", "top", design,
                             clockOnly + "set_input_delay -clock clk_a 2 [get_ports din]\n"
                                         "set_input_delay -clock clk_a 2 [get_ports {sub_in unused_in}]\n");
    CHECK(good.count("Setup_port01") == 0);

    const auto noSdc = runCdc("setup_port01_nosdc", "top", design);
    CHECK(noSdc.count("Setup_port01") == 0);
}

TEST_CASE("CDC structural: packed-struct fields of a child-driven port reach the synchronizer",
          "[cdc][structural][connectivity][struct-port]") {
    const std::string regs = R"(
typedef struct packed { logic [3:0] en; logic [3:0] param; } reg2hw_t;
module regs(input logic clk_i, rst_ni, input logic [7:0] wd, output reg2hw_t reg2hw);
  always_ff @(posedge clk_i or negedge rst_ni) if (!rst_ni) reg2hw <= '0; else reg2hw <= wd;
endmodule
)";
    const std::string top = R"(
module top(input logic clk_a, clk_b, rst_ni, input logic [7:0] wd, output logic [7:0] q);
  reg2hw_t r;
  regs u_regs(.clk_i(clk_a), .rst_ni, .wd, .reg2hw(r));
  cdc_blk u_cdc(.clk_b, .rst_ni, .reg2hw(r), .q);
endmodule
)";
    // PWM-style: a net declaration concatenates struct fields of an input port.
    const auto concat = runCdc("struct_port_concat", "top", kSync2 + regs + R"(
module cdc_blk(input logic clk_b, rst_ni, input reg2hw_t reg2hw, output logic [7:0] q);
  wire [7:0] cfg = {reg2hw.en, reg2hw.param};
  for (genvar i = 0; i < 8; i++) begin : g_s
    sync2 u_sync(.clk(clk_b), .rst_n(rst_ni), .d(cfg[i]), .q(q[i]));
  end
endmodule
)" + top,
                               kAsyncAB);
    bool fromStruct = false;
    for (const auto& c : concat.result.crossings)
        fromStruct |= c.source_signal == "top.u_regs.reg2hw";
    CHECK(fromStruct);

    // A field used directly as the synchronizer input.
    const auto member = runCdc("struct_port_member", "top", kSync2 + regs + R"(
module cdc_blk(input logic clk_b, rst_ni, input reg2hw_t reg2hw, output logic [7:0] q);
  sync2 u_sync(.clk(clk_b), .rst_n(rst_ni), .d(reg2hw.en[0]), .q(q[0]));
  assign q[7:1] = '0;
endmodule
)" + top,
                               kAsyncAB);
    bool memberFromStruct = false;
    for (const auto& c : member.result.crossings)
        memberFromStruct |= c.source_signal == "top.u_regs.reg2hw" && c.dest_signal.find("u_sync") != std::string::npos;
    CHECK(memberFromStruct);
}

TEST_CASE("CDC structural: struct fields driven by grandchild register outputs reach the synchronizer",
          "[cdc][structural][connectivity][struct-port]") {
    // OpenTitan reg_top shape: each reg2hw field is the q output of a subreg.
    const auto run = runCdc("struct_port_subreg", "top", kSync2 + R"(
typedef struct packed { struct packed { logic q; } en; struct packed { logic [2:0] q; } param; } reg2hw_t;
module subreg #(parameter int W = 1) (input logic clk_i, rst_ni, input logic [W-1:0] wd, output logic [W-1:0] q);
  always_ff @(posedge clk_i or negedge rst_ni) if (!rst_ni) q <= '0; else q <= wd;
endmodule
module reg_top(input logic clk_i, rst_ni, input logic [3:0] wd, output reg2hw_t reg2hw);
  subreg u_en(.clk_i, .rst_ni, .wd(wd[0]), .q(reg2hw.en.q));
  subreg #(.W(3)) u_param(.clk_i, .rst_ni, .wd(wd[3:1]), .q(reg2hw.param.q));
endmodule
module cdc_blk(input logic clk_b, rst_ni, input reg2hw_t reg2hw, output logic q);
  wire en = reg2hw.en.q;
  sync2 u_sync(.clk(clk_b), .rst_n(rst_ni), .d(en), .q(q));
endmodule
module top(input logic clk_a, clk_b, rst_ni, input logic [3:0] wd, output logic q);
  reg2hw_t r;
  reg_top u_reg(.clk_i(clk_a), .rst_ni, .wd, .reg2hw(r));
  cdc_blk u_cdc(.clk_b, .rst_ni, .reg2hw(r), .q);
endmodule
)",
                            kAsyncAB);
    bool found = false;
    for (const auto& c : run.result.crossings)
        found |= c.source_signal == "top.u_reg.u_en.q" && c.dest_signal.find("u_sync") != std::string::npos;
    CHECK(found);
}
