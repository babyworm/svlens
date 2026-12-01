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
#include <utility>
#include <vector>
#include <unistd.h>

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

CdcRun runCdc(const std::string& name, const std::string& top, const std::string& source, const std::string& sdc = {},
              const std::vector<std::string>& extra_args = {}) {
    const auto dir = fs::temp_directory_path() / "svlens_cdc_structural_rules";
    fs::create_directories(dir);
    const auto fixture = name + "_" + std::to_string(::getpid());
    const auto sv = dir / (fixture + ".sv");
    std::ofstream(sv) << source;
    cdccli::CdcCliOptions opts;
    opts.topModule = top;
    opts.quiet = true;
    if (!sdc.empty()) {
        const auto sdcPath = dir / (fixture + ".sdc");
        std::ofstream(sdcPath) << sdc;
        opts.sdcFile = sdcPath.string();
    }
    connect::CompilationSession session;
    std::vector<std::string> args = {"test", "--top", top, sv.string()};
    args.insert(args.end(), extra_args.begin(), extra_args.end());
    std::string error;
    REQUIRE(session.compile(args, &error));
    CdcRun run{cdccli::analyzeCdcCompilation(session.compilation(), opts)};
    fs::remove(sv);
    if (!opts.sdcFile.empty())
        fs::remove(opts.sdcFile);
    return run;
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

TEST_CASE("CDC structural: a confirmed open child clock is Clock_info03b", "[cdc][structural][clock]") {
    const auto run = runCdc("open_child_clock", "top", R"(
module leaf (input logic clk, rst_n, d, output logic q, r);
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) q <= 1'b0; else q <= d;
  always @(negedge clk) r <= d;
endmodule
module top (input logic clk, rst_n, d, output logic [1:0] q, r, output logic local_q);
  leaf u_open (.clk(), .rst_n, .d, .q(q[0]), .r(r[0]));
  leaf u_live (.clk, .rst_n, .d, .q(q[1]), .r(r[1]));
  always_ff @(posedge clk) local_q <= d;
endmodule
)");
    CHECK(run.count("Clock_info03b", Category::Violation) == 2);
    for (const auto* sink : {"top.u_open.q", "top.u_open.r"}) {
        const auto* finding = run.find("top.u_open.clk", sink);
        REQUIRE(finding);
        CHECK(finding->rule == "Clock_info03b");
    }
}

TEST_CASE("CDC structural: an empty hookup alone does not prove a floating clock", "[cdc][structural][clock]") {
    const auto run = runCdc("open_clock_controls", "top", R"(
`unconnected_drive pull1
module pulled_port (input wire clk, d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
`nounconnected_drive
module default_port (input logic clk = 1'b0, input logic d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
module pulled_net (input tri0 clk, input logic d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
module internal_driver (input wire clk, input logic d, clk_i, output logic q);
  assign clk = clk_i;
  always_ff @(posedge clk) q <= d;
endmodule
module bound_port (input wire clk, input logic d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
module top (input logic clk, d, output logic [4:0] q);
  pulled_port u_pulled (.clk(), .d, .q(q[0]));
  default_port u_default (.clk(), .d, .q(q[1]));
  pulled_net u_tri (.clk(), .d, .q(q[2]));
  internal_driver u_internal (.clk(), .d, .clk_i(clk), .q(q[3]));
  bound_port u_constant (.clk(1'b0), .d, .q(q[4]));
endmodule
)");
    CHECK(run.count("Clock_info03b") == 0);
    CHECK(run.result.ff_nodes.size() == 5);
}

TEST_CASE("CDC structural: indirect clock wiring can hide a driver", "[cdc][structural][clock]") {
    const auto run = runCdc("open_clock_indirect", "top", R"(
module leaf (input var logic clk, input logic d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
module drive_clk (input logic source, output wire q);
  assign q = source;
endmodule
module with_switch (input wire clk, clk_i, input logic d, output logic q);
  tran u_switch(clk, clk_i);
  always_ff @(posedge clk) q <= d;
endmodule
module with_child_driver (input wire clk, input logic clk_i, d, output logic q);
  drive_clk u_drive (.source(clk_i), .q(clk));
  always_ff @(posedge clk) q <= d;
endmodule
module with_alias (input wire clk, input logic d, output logic q);
  wire local_clk = clk;
  always_ff @(posedge local_clk) q <= d;
endmodule
module top (input wire clk, input logic d, output logic [4:0] q);
  leaf u_omitted (.d, .q(q[0]));
  leaf u_forced (.clk(), .d, .q(q[1]));
  initial force u_forced.clk = clk;
  with_switch u_tran (.clk(), .clk_i(clk), .d, .q(q[2]));
  with_child_driver u_child (.clk(), .clk_i(clk), .d, .q(q[3]));
  with_alias u_alias (.clk(), .d, .q(q[4]));
endmodule
)");
    CHECK(run.result.ff_nodes.size() == 5);
    CHECK(run.count("Clock_info03b") == 2);
    for (const auto* path : {"top.u_omitted", "top.u_alias"}) {
        const auto* finding = run.find(std::string(path) + ".clk", std::string(path) + ".q");
        REQUIRE(finding);
        CHECK(finding->rule == "Clock_info03b");
        CHECK(finding->category == Category::Violation);
    }
}

TEST_CASE("CDC structural: Clock_info03b traces local renames and nested input ports", "[cdc][structural][clock]") {
    const std::string design = R"(
module edge_leaf (input wire timing_i = 1'b1, input logic d, output logic q);
  always_ff @(posedge timing_i) q <= d;
endmodule
module relay (input wire incoming, input logic d, output wire q);
  edge_leaf u_leaf (.timing_i(incoming), .d, .q);
endmodule
module renamed (input wire incoming, input logic d, output logic q);
  wire local_clk;
  if (1) begin : gen_rename
    assign local_clk = incoming;
  end
  always_ff @(negedge local_clk) q <= d;
endmodule
module combined (input wire incoming, input logic d, output wire q);
  wire local_clk = incoming;
  relay u_mid (.incoming(local_clk), .d, .q);
endmodule
)";
    const auto dut = runCdc("open_clock_relays", "top", design + R"(
module top (input logic d, output wire [2:0] q);
  renamed u_assign (.incoming(), .d, .q(q[0]));
  relay u_nested (.incoming(), .d, .q(q[1]));
  combined u_combined (.d, .q(q[2]));
endmodule
)");
    CHECK(dut.result.ff_nodes.size() == 3);
    CHECK(dut.result.crossings.size() == 3);
    CHECK(dut.count("Clock_info03b", Category::Violation) == 3);
    for (const auto& [source, sink] : {std::pair{"top.u_assign.incoming", "top.u_assign.q"},
                                       std::pair{"top.u_nested.incoming", "top.u_nested.u_leaf.q"},
                                       std::pair{"top.u_combined.incoming", "top.u_combined.u_mid.u_leaf.q"}}) {
        const auto* finding = dut.find(source, sink);
        CHECK((finding && finding->rule == "Clock_info03b"));
    }

    const auto driven = runCdc("driven_clock_relays", "top", design + R"(
module top (input wire clk, input logic d, output wire [2:0] q);
  renamed u_assign (.incoming(clk), .d, .q(q[0]));
  relay u_nested (.incoming(1'b0), .d, .q(q[1]));
  combined u_combined (.incoming(clk), .d, .q(q[2]));
endmodule
)");
    CHECK(driven.result.ff_nodes.size() == 3);
    CHECK(driven.result.crossings.empty());
}

TEST_CASE("CDC structural: driver and clock gate controls stay quiet through clock relays",
          "[cdc][structural][clock]") {
    const auto run = runCdc("driven_clock_relay_controls", "top", R"(
module leaf (input wire clk, input logic d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
module drive (input logic live, output wire out);
  assign out = live;
endmodule
module inout_drive (input logic live, inout wire out);
  assign out = live;
endmodule
module ref_port (input logic live, ref logic out);
  always @* out = live;
endmodule
module relay #(parameter int MODE = 0) (input wire clk, input logic live, d, output wire q);
  wire local_clk = clk;
  if (MODE == 1) buf u_buf(local_clk, live);
  if (MODE == 2) drive u_drive(.live, .out(local_clk));
  if (MODE == 3) inout_drive u_drive(.live, .out(local_clk));
  leaf u_leaf (.clk(local_clk), .d, .q);
endmodule
module gate (input wire clk, input logic live, d, output wire q);
  logic enable_latched;
  always_latch if (!clk) enable_latched = live;
  wire gated_clk = clk & enable_latched;
  leaf u_leaf (.clk(gated_clk), .d, .q);
endmodule
module ref_driver (input wire clk, input logic d, output logic q);
  logic local_clk;
  assign local_clk = clk;
  task automatic write_clock(ref logic target);
    target = 1'b0;
  endtask
  initial write_clock(local_clk);
  always @(posedge local_clk) q <= d;
endmodule
module port_ref_driver (input wire clk, input logic live, d, output logic q);
  logic local_clk;
  assign local_clk = clk;
  ref_port u_ref (.live, .out(local_clk));
  always @(posedge local_clk) q <= d;
endmodule
module clocking_driver (input wire clk, input logic live, d, output logic q);
  wire local_clk = clk;
  clocking cb @(posedge live);
    output driven = local_clk;
  endclocking
  initial cb.driven <= 1'b1;
  always_ff @(posedge local_clk) q <= d;
endmodule
module written (input var logic clk, input logic d, output logic q);
  wire local_clk = clk;
  always @(posedge local_clk) q <= d;
endmodule
module defaults (input logic clk = 1'b1, input logic d, output wire q);
  leaf u_leaf (.clk, .d, .q);
endmodule
`unconnected_drive pull0
module pulled (input wire clk, input logic d, output wire q);
  leaf u_leaf (.clk, .d, .q);
endmodule
`nounconnected_drive
module top (input logic live, d, output wire [11:0] q);
  relay u_force (.clk(), .live, .d, .q(q[0]));
  initial force u_force.u_leaf.clk = live;
  relay u_force_root (.clk(), .live, .d, .q(q[1]));
  initial force u_force_root.clk = live;
  relay #(1) u_primitive (.clk(), .live, .d, .q(q[2]));
  relay #(2) u_output (.clk(), .live, .d, .q(q[3]));
  relay #(3) u_inout (.clk(), .live, .d, .q(q[4]));
  gate u_gate (.clk(), .live, .d, .q(q[5]));
  ref_driver u_ref (.clk(), .d, .q(q[6]));
  defaults u_default (.clk(), .d, .q(q[7]));
  pulled u_pulled (.clk(), .d, .q(q[8]));
  written u_write (.clk(), .d, .q(q[9]));
  initial u_write.clk = live;
  port_ref_driver u_ref_port (.clk(), .live, .d, .q(q[10]));
  clocking_driver u_clocking (.clk(), .live, .d, .q(q[11]));
endmodule
)");
    CHECK(run.result.ff_nodes.size() == 12);
    CHECK(run.result.crossings.empty());
}

TEST_CASE("CDC structural: opaque and cross-root clock writers stay quiet", "[cdc][structural][clock]") {
    const auto run = runCdc("opaque_clock_drivers", "top", R"(
task automatic force_clock;
  force top.u_unit.u_side.clk = 1'b1;
endtask
module leaf (input wire clk, input logic d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
module opaque_sink (input wire clk);
  black_box u_black_box (.p(clk));
endmodule
module opaque_relay (input wire incoming, input logic d, output wire q);
  wire local_clk = incoming;
  opaque_sink u_opaque (.clk(local_clk));
  leaf u_sink (.clk(local_clk), .d, .q);
endmodule
module forced_relay (input wire incoming, input logic d, output wire q);
  leaf u_side (.clk(incoming), .d, .q());
  leaf u_sink (.clk(incoming), .d, .q);
endmodule
module top (input logic d, output wire [2:0] q);
  opaque_relay u_opaque (.incoming(), .d, .q(q[0]));
  forced_relay u_forced (.incoming(), .d, .q(q[1]));
  forced_relay u_unit (.incoming(), .d, .q(q[2]));
  initial force_clock();
endmodule
module tb;
  initial force top.u_forced.u_side.clk = 1'b1;
endmodule
)",
                            {}, {"--top", "tb", "--ignore-unknown-modules"});
    CHECK(run.result.ff_nodes.size() == 5);
    CHECK(run.result.crossings.empty());
}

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

namespace {
// prim_pulse_sync shape: source toggle, 2FF level sync, edge-detect XOR on
// the synchronized level and one more destination flop.
const std::string kPulseSync = R"(
module psync(input logic clk_src, rst_src_n, src_pulse, clk_dst, rst_dst_n, output logic dst_pulse);
  logic src_level, dst_level, dst_level_q;
  always_ff @(posedge clk_src or negedge rst_src_n)
    if (!rst_src_n) src_level <= 1'b0; else src_level <= src_level ^ src_pulse;
  sync2 u_sync(.clk(clk_dst), .rst_n(rst_dst_n), .d(src_level), .q(dst_level));
  always_ff @(posedge clk_dst or negedge rst_dst_n)
    if (!rst_dst_n) dst_level_q <= 1'b0; else dst_level_q <= dst_level;
  assign dst_pulse = dst_level_q ^ dst_level;
endmodule
)";

std::string pulseQualifiedTop(const std::string& qualifier_module) {
    return R"(
module top(input logic clk_a, clk_b, rst_n, go, input logic [7:0] din, output logic [7:0] dout);
  logic [7:0] ra; logic ld;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) ra <= '0; else if (go) ra <= din;
  )" + qualifier_module +
           R"( u_ps(.clk_src(clk_a), .rst_src_n(rst_n), .src_pulse(go), .clk_dst(clk_b), .rst_dst_n(rst_n),
           .dst_pulse(ld));
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) dout <= '0; else if (ld) dout <= ra;
endmodule
)";
}
} // namespace

TEST_CASE("CDC structural: a bus captured under a pulse-synchronizer output is a qualified transfer",
          "[cdc][structural][mcp]") {
    const auto good = runCdc("mcp_pulse_ok", "top", kSync2 + kPulseSync + pulseQualifiedTop("psync"), kAsyncAB);
    const auto* data = good.find("top.ra", "top.dout");
    REQUIRE(data);
    CHECK(data->category == Category::Info);
    CHECK(data->sync_type == sv_cdccheck::SyncType::MuxSync);
    CHECK(good.result.violation_count() == 0);
}

TEST_CASE("CDC structural: data captured on a req/ack synchronized acknowledge is a qualified transfer",
          "[cdc][structural][mcp]") {
    // prim_sync_reqack shape: the requester-side ack is a case-selected
    // phase of the synchronized ack, read through an always_comb. The data
    // producer (clk_b) is the ack side; the capture (clk_a) waits for it.
    const auto run = runCdc("mcp_reqack_ok", "top", kSync2 + R"(
module reqack(input logic clk_src, rst_src_n, clk_dst, rst_dst_n, src_req_i, dst_ack_i,
              output logic src_ack_o, dst_req_o);
  typedef enum logic {EVEN, ODD} fsm_e;
  fsm_e src_fsm_cs, src_fsm_ns;
  logic src_req_d, src_req_q, src_ack, dst_ack_q;
  sync2 u_req(.clk(clk_dst), .rst_n(rst_dst_n), .d(src_req_q), .q(dst_req_o));
  sync2 u_ack(.clk(clk_src), .rst_n(rst_src_n), .d(dst_ack_q), .q(src_ack));
  always_comb begin
    src_fsm_ns = src_fsm_cs;
    src_req_d = src_req_q;
    src_ack_o = 1'b0;
    unique case (src_fsm_cs)
      EVEN: begin
        src_req_d = src_req_i;
        src_ack_o = src_ack;
        if (src_req_i & src_ack_o) src_fsm_ns = ODD;
      end
      ODD: begin
        src_req_d = ~src_req_i;
        src_ack_o = ~src_ack;
        if (src_req_i & src_ack_o) src_fsm_ns = EVEN;
      end
      default: ;
    endcase
  end
  always_ff @(posedge clk_src or negedge rst_src_n)
    if (!rst_src_n) begin src_fsm_cs <= EVEN; src_req_q <= 1'b0; end
    else begin src_fsm_cs <= src_fsm_ns; src_req_q <= src_req_d; end
  always_ff @(posedge clk_dst or negedge rst_dst_n)
    if (!rst_dst_n) dst_ack_q <= 1'b0; else dst_ack_q <= dst_ack_q ^ dst_ack_i;
endmodule
module top(input logic clk_a, clk_b, rst_n, go, input logic [7:0] din, output logic [7:0] key);
  logic [7:0] kd; logic req, ack, dreq;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) kd <= '0; else if (dreq) kd <= din;
  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) req <= 1'b0; else if (req && ack) req <= 1'b0; else if (go) req <= 1'b1;
  reqack u_ra(.clk_src(clk_a), .rst_src_n(rst_n), .clk_dst(clk_b), .rst_dst_n(rst_n), .src_req_i(req),
              .src_ack_o(ack), .dst_req_o(dreq), .dst_ack_i(dreq));
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) key <= '0; else if (req && ack) key <= kd;
endmodule
)",
                            kAsyncAB);
    const auto* data = run.find("top.kd", "top.key");
    REQUIRE(data);
    CHECK(data->category == Category::Info);
    CHECK(data->sync_type == sv_cdccheck::SyncType::MuxSync);
}

TEST_CASE("CDC structural: a child-output qualifier that reads an unsynchronized flop stays a violation",
          "[cdc][structural][mcp]") {
    // The edge detector reads the metastable first stage.
    const auto stage1 = runCdc("mcp_pulse_stage1", "top", R"(
module psync1(input logic clk_src, rst_src_n, src_pulse, clk_dst, rst_dst_n, output logic dst_pulse);
  logic src_level, m, m_q;
  always_ff @(posedge clk_src or negedge rst_src_n)
    if (!rst_src_n) src_level <= 1'b0; else src_level <= src_level ^ src_pulse;
  always_ff @(posedge clk_dst or negedge rst_dst_n) if (!rst_dst_n) {m_q, m} <= '0; else {m_q, m} <= {m, src_level};
  assign dst_pulse = m_q ^ m;
endmodule
)" + pulseQualifiedTop("psync1"),
                               kAsyncAB);
    const auto* raw = stage1.find("top.ra", "top.dout");
    REQUIRE(raw);
    CHECK(raw->category == Category::Violation);

    // A synchronized level gated with an unsynchronized input is not a
    // synchronized qualifier either.
    const auto mixed = runCdc("mcp_pulse_mixed", "top", kSync2 + R"(
module psync_mix(input logic clk_src, rst_src_n, src_pulse, clk_dst, rst_dst_n, output logic dst_pulse);
  logic src_level, dst_level;
  always_ff @(posedge clk_src or negedge rst_src_n)
    if (!rst_src_n) src_level <= 1'b0; else src_level <= src_level ^ src_pulse;
  sync2 u_sync(.clk(clk_dst), .rst_n(rst_dst_n), .d(src_level), .q(dst_level));
  assign dst_pulse = dst_level & src_pulse;
endmodule
)" + pulseQualifiedTop("psync_mix"),
                              kAsyncAB);
    const auto* mixedData = mixed.find("top.ra", "top.dout");
    REQUIRE(mixedData);
    CHECK(mixedData->category == Category::Violation);
}

namespace {
// `ra` (clk_a) is captured by `dout` (clk_b) under `capture`; `v2` is the
// second stage of the valid synchronizer and `lq` a clk_b-local toggle that
// receives no crossing. `body` declares extra clk_b logic.
CdcRun runQualifier(const std::string& name, const std::string& capture, const std::string& body = {}) {
    return runCdc(name, "top",
                  R"(
module top(input logic clk_a, clk_b, rst_n, input logic [7:0] din, input logic vld_a, input logic [1:0] mode,
           output logic [7:0] dout);
  logic [7:0] ra; logic va, v1, v2, lq, en;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) begin ra <= '0; va <= 1'b0; end
    else begin va <= vld_a; if (vld_a) ra <= din; end
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {v2,v1} <= '0; else {v2,v1} <= {v1,va};
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) lq <= 1'b0; else lq <= ~lq;
  )" + body + R"(
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) dout <= '0; else )" +
                      capture + R"(
endmodule
)",
                  kAsyncAB);
}

Category qualifierCategory(const CdcRun& run) {
    const auto* data = run.find("top.ra", "top.dout");
    REQUIRE(data);
    return data->category;
}

void checkQualifiedBundle(const CdcRun& run) {
    const auto* data = run.find("top.ra", "top.dout");
    REQUIRE(data);
    CHECK(data->category == Category::Info);
    CHECK(data->sync_type == sv_cdccheck::SyncType::MuxSync);
    CHECK(run.count("Ac_cdc01", Category::Info) == 2);
    CHECK(run.count("Ac_cdc03") == 0);
}
} // namespace

TEST_CASE("CDC structural: a synchronized enable ORed with a local flop does not qualify the capture",
          "[cdc][structural][mcp][qualifier]") {
    // lq alone loads dout while ra may be changing.
    CHECK(qualifierCategory(runQualifier("qual_or", "if (v2 | lq) dout <= ra;")) == Category::Violation);
    CHECK(qualifierCategory(runQualifier("qual_lor", "if (v2 || lq) dout <= ra;")) == Category::Violation);
    CHECK(qualifierCategory(runQualifier("qual_wire_or", "if (en) dout <= ra;", "assign en = v2 | lq;")) ==
          Category::Violation);
    CHECK(qualifierCategory(runQualifier("qual_xor_local", "if (v2 ^ lq) dout <= ra;")) == Category::Violation);
    CHECK(qualifierCategory(runQualifier("qual_ternary_local", "if (lq ? v2 : lq) dout <= ra;")) ==
          Category::Violation);
    CHECK(qualifierCategory(runQualifier("qual_not_and", "if (!(v2 & lq)) dout <= ra;")) == Category::Violation);
    // A second load path that only the local flop enables.
    CHECK(qualifierCategory(runQualifier("qual_two_paths", "if (v2) dout <= ra; else if (lq) dout <= ra;")) ==
          Category::Violation);
    // Each path is gated by v2, but on opposite levels: together they load
    // whenever lq equals v2.
    CHECK(qualifierCategory(
              runQualifier("qual_split_levels", "if (lq) begin if (v2) dout <= ra; end else if (!v2) dout <= ra;")) ==
          Category::Violation);
    CHECK(qualifierCategory(runQualifier("qual_comb_case", "if (en) dout <= ra;",
                                         "always_comb case (lq) 1'b0: en = v2; default: en = 1'b1; endcase")) ==
          Category::Violation);
}

TEST_CASE("CDC structural: combinational wrappers preserve a synchronized qualifier", "[cdc][mcp][qualifier-gaps]") {
    const std::string capture = "if (en) dout <= ra;";
    const std::string function = "function automatic logic pass(input logic x); return x; endfunction ";
    const std::string task = "task automatic setv(output logic o, input logic x); o = x; endtask ";
    checkQualifiedBundle(runQualifier("qual_function", capture, function + "always_comb en = pass(v2);"));
    checkQualifiedBundle(runQualifier("qual_task", capture, task + "always_comb setv(en, v2);"));
    for (const auto& loop : {"for (int i = 0; i < 1; i++)", "repeat (1)", "foreach (mode[i])"}) {
        CAPTURE(loop);
        checkQualifiedBundle(
            runQualifier("qual_loop", capture, std::string("always_comb begin en = 0; ") + loop + " en = v2; end"));
    }
    CHECK(qualifierCategory(runQualifier("qual_function_first", capture, function + "always_comb en = pass(v1);")) ==
          Category::Violation);
    CHECK(qualifierCategory(
              runQualifier("qual_func_bypass", capture,
                           "function automatic logic bypass(input logic x); return x | mode[0]; endfunction "
                           "always_comb en = bypass(v2);")) == Category::Violation);
    CHECK(qualifierCategory(runQualifier("qual_task_local", capture, task + "always_comb setv(en, lq);")) ==
          Category::Violation);
    CHECK(qualifierCategory(runQualifier("qual_task_bypass", capture,
                                         "task automatic setv(input logic x, output logic o); o = x | mode[0]; endtask "
                                         "always_comb begin en = v2; setv(v2, en); end")) == Category::Violation);
    CHECK(qualifierCategory(runQualifier("qual_func_latch", capture,
                                         function + "always_comb if (lq) en = pass(v2);")) == Category::Violation);
    const std::string shadow = "always_comb begin logic v2; v2 = mode[0]; ";
    CHECK(qualifierCategory(runQualifier("qual_func_shadow", capture, function + shadow + "en = pass(v2); end")) ==
          Category::Violation);
    CHECK(qualifierCategory(runQualifier("qual_task_shadow", capture, task + shadow + "setv(en, v2); end")) ==
          Category::Violation);
    CHECK(qualifierCategory(runQualifier("qual_loop_bypass", capture,
                                         "always_comb begin en = 1; for (int i=0; i<0; i++) en = v2; end")) ==
          Category::Violation);
    CHECK(qualifierCategory(runQualifier("qual_loop_latch", capture,
                                         "always_comb for (int i=0; i<mode; i++) en = v2;")) == Category::Violation);
}

TEST_CASE("CDC structural: a primary input can mask a synchronized qualifier", "[cdc][mcp][qualifier-gaps]") {
    checkQualifiedBundle(runQualifier("qual_mode_direct", "if (v2 & mode[0]) dout <= ra;"));
    checkQualifiedBundle(runQualifier("qual_mode_comb", "if (en) dout <= ra;", "always_comb en = v2 & mode[0];"));
    for (const auto& guard : {"mode[0]", "mode[0] | v2", "mode[0] ^ v2", "!(v2 & mode[0])", "v1 & mode[0]", "v2 & v1",
                              "(mode[0] & v2) ? v2 : !v2", "(v2 & mode[0]) ^ v2"}) {
        CAPTURE(guard);
        CHECK(qualifierCategory(runQualifier("qual_mode_bypass", std::string("if (") + guard + ") dout <= ra;")) ==
              Category::Violation);
    }
}

TEST_CASE("CDC structural: hierarchical qualifiers use the referenced synchronizer stage",
          "[cdc][mcp][qualifier-gaps]") {
    const std::string design = R"(
module sync2(input logic clk, d, output logic q);
  logic s1, s2;
  always_ff @(posedge clk) begin s1 <= d; s2 <= s1; end
  assign q = s2;
endmodule
module top(input logic clk_a, clk_b, vld, input logic [7:0] din, output logic [7:0] dout);
  logic [7:0] ra; logic va, unused1, unused2, en;
  always_ff @(posedge clk_a) begin va <= vld; if (vld) ra <= din; end
  sync2 u_sync(.clk(clk_b), .d(va), .q(unused1));
  sync2 u_other(.clk(clk_b), .d(vld), .q(unused2));
  always_comb en = u_sync.s2;
  always_ff @(posedge clk_b) if ()";
    for (const auto& guard : {"u_sync.s2", "en", "u_sync.s1", "u_other.s2"}) {
        CAPTURE(guard);
        const auto run = runCdc("qual_hier", "top", design + guard + ") dout <= ra; endmodule", kAsyncAB);
        if (std::string_view(guard) == "u_sync.s2" || std::string_view(guard) == "en")
            checkQualifiedBundle(run);
        else
            CHECK(qualifierCategory(run) == Category::Violation);
    }
}

TEST_CASE("CDC structural: case captures retain their data crossings and qualifiers",
          "[cdc][structural][mcp][case-capture]") {
    SECTION("unsynchronized case-item capture") {
        CHECK(qualifierCategory(runQualifier("case_capture_unsync",
                                             "case (lq) 1'b1: dout <= ra; default: ; endcase")) == Category::Violation);
    }
    SECTION("unsynchronized default capture") {
        CHECK(qualifierCategory(
                  runQualifier("case_capture_default", "case (lq) 1'b1: dout <= '0; default: dout <= ra; endcase")) ==
              Category::Violation);
    }
    SECTION("outer synchronized enable still gates every case arm") {
        CHECK(qualifierCategory(runQualifier(
                  "case_capture_outer",
                  "if (v2) case ({vld_a, 1'b0}) 2'b00: dout <= ra; default: dout <= ~ra; endcase")) == Category::Info);
    }
    SECTION("case on synchronized enable") {
        CHECK(qualifierCategory(runQualifier("case_capture_stage", "case (v2) 1'b1: dout <= ra; default: ; endcase")) ==
              Category::Info);
    }
    SECTION("default after synchronized zero case") {
        CHECK(qualifierCategory(runQualifier("case_capture_stage_default",
                                             "case (v2) 1'b0: ; default: dout <= ra; endcase")) == Category::Info);
    }
    SECTION("both enable levels load the data unconditionally") {
        CHECK(qualifierCategory(
                  runQualifier("case_capture_both_levels", "case (v2) 1'b0: dout <= ra; 1'b1: dout <= ra; endcase")) ==
              Category::Violation);
    }
    SECTION("wildcard case must not hide an unsynchronized capture") {
        CHECK(qualifierCategory(runQualifier(
                  "case_capture_wildcard", "casez (lq) 1'b?: dout <= ra; default: ; endcase")) == Category::Violation);
    }
    SECTION("pattern case must not hide an unsynchronized capture") {
        CHECK(qualifierCategory(
                  runQualifier("case_capture_pattern", "case (lq) matches 1'b1: dout <= ra; default: ; endcase")) ==
              Category::Violation);
    }
    SECTION("known case does not introduce its inactive data source") {
        const auto run =
            runQualifier("case_capture_known", "case (1'b0) 1'b0: dout <= '0; default: dout <= ra; endcase");
        CHECK(run.find("top.ra", "top.dout") == nullptr);
    }
}

TEST_CASE("CDC structural: a synchronized enable gated by a local flop qualifies the capture",
          "[cdc][structural][mcp][qualifier]") {
    CHECK(qualifierCategory(runQualifier("qual_and", "if (v2 & lq) dout <= ra;")) == Category::Info);
    CHECK(qualifierCategory(runQualifier("qual_land", "if (lq && v2) dout <= ra;")) == Category::Info);
    CHECK(qualifierCategory(runQualifier("qual_wire_and", "if (en) dout <= ra;", "assign en = v2 & lq;")) ==
          Category::Info);
    CHECK(qualifierCategory(runQualifier("qual_nested", "if (lq) begin if (v2) dout <= ra; end")) == Category::Info);
    CHECK(qualifierCategory(runQualifier("qual_ternary_gate", "if (lq ? v2 : 1'b0) dout <= ra;")) == Category::Info);
    CHECK(qualifierCategory(runQualifier("qual_not_or", "if (!(!v2 | lq)) dout <= ra;")) == Category::Info);
    CHECK(qualifierCategory(runQualifier("qual_active_low", "if (!v2) dout <= ra;")) == Category::Info);
    // A local clear loads a constant, not the crossing data.
    CHECK(qualifierCategory(runQualifier("qual_local_clear", "if (lq) dout <= '0; else if (v2) dout <= ra;")) ==
          Category::Info);
    CHECK(qualifierCategory(runQualifier("qual_comb_case_gate", "if (en) dout <= ra;",
                                         "always_comb case (lq) 1'b0: en = v2; default: en = 1'b0; endcase")) ==
          Category::Info);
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

TEST_CASE("CDC structural: self-clearing feedback can pulse across a fast-to-slow synchronizer",
          "[cdc][structural][pulse]") {
    const std::string sdc = "create_clock -name clk_a -period 2 [get_ports clk_a]\n"
                            "create_clock -name clk_b -period 10 [get_ports clk_b]\n"
                            "set_clock_groups -asynchronous -group {clk_a} -group {clk_b}\n";
    const auto check = [&](const std::string& update, bool pulse) {
        CAPTURE(update);
        const auto run = runCdc("pulse_feedback", "top", R"(
module top(input logic clk_a, clk_b, rst_n, d, en, output logic q);
  logic p, r, s1;
  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) begin r <= 0; p <= 0; end
    else begin r <= d; )" + update + R"( end
  always_ff @(posedge clk_b or negedge rst_n)
    if (!rst_n) {q,s1} <= 0; else {q,s1} <= {s1,p};
endmodule
)",
                                sdc);
        const auto* crossing = run.find("top.p", "top.s1");
        REQUIRE(crossing);
        CHECK(crossing->rule == (pulse ? "Ac_cdc01a" : "Ac_cdc01"));
        CHECK(crossing->category == (pulse ? Category::Caution : Category::Info));
    };

    check("p <= d & ~p;", true);
    check("p <= !p && d;", true);
    check("if (p) p <= 1'b0; else p <= r;", true);
    check("p <= p ^ d;", false);
    check("p <= p ~^ d;", false);
    check("if (en) p <= ~p;", false);
    check("if (en) p <= d;", false);
    check("p <= en ? d : p;", false);
    check("p <= (p | d) & ~en;", false);
    check("if (en) p <= d & ~p;", false);
    check("if (!p) p <= d;", false);
    check("p <= d & ~p; if (en) p <= d;", false);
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

TEST_CASE("CDC structural: guarded synchronized data loads converge at the capture FF", "[cdc][structural][conv]") {
    const auto check = [](const std::string& clock, const std::string& capture, bool converges) {
        CAPTURE(clock, capture);
        const auto run = runCdc("conv03_guard", "top", kSync2 + R"(
module top(input logic clk_a, clk_b, clk_c, rst_n, x, y, output logic out, other);
  logic data_src, ctrl_src, data_sync, ctrl_sync;
  always_ff @(posedge clk_a) data_src <= x;
  always_ff @(posedge )" + clock + R"() ctrl_src <= y;
  sync2 u_data(.clk(clk_b), .rst_n, .d(data_src), .q(data_sync));
  sync2 u_ctrl(.clk(clk_b), .rst_n, .d(ctrl_src), .q(ctrl_sync));
  wire gate = !ctrl_sync;
  wire rst_sync_n = ctrl_sync;
  always_ff @(posedge clk_b) begin
    )" + capture + R"(
  end
endmodule
)");
        CHECK(run.count("Ac_conv03") == (converges ? 2 : 0));
        for (const auto& [source, sync] :
             {std::pair{"top.data_src", "top.u_data.m"}, std::pair{"top.ctrl_src", "top.u_ctrl.m"}}) {
            const auto* crossing = run.find(source, sync);
            REQUIRE(crossing);
            if (converges) {
                CHECK(crossing->rule == "Ac_conv03");
                CHECK(crossing->category == Category::Caution);
                CHECK(crossing->recommendation.find("top.out;") != std::string::npos);
            }
        }
    };

    check("clk_c", "if (ctrl_sync) out <= data_sync; other <= ctrl_sync;", true);
    check("clk_c", "if (gate) out <= data_sync; other <= ctrl_sync;", true);
    check("clk_c", "if (ctrl_sync) out <= data_sync; else out <= 1'b0; other <= ctrl_sync;", true);
    check("clk_a", "if (ctrl_sync) out <= data_sync; other <= ctrl_sync;", false);
    check("clk_c", "out <= data_sync; if (ctrl_sync) other <= y;", false);
    check("clk_c", "if (ctrl_sync) out <= y; out <= data_sync; other <= ctrl_sync;", false);
    check("clk_c", "if (!rst_sync_n) out <= 1'b0; else out <= data_sync; other <= ctrl_sync;", false);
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

TEST_CASE("Setup_port01 follows data and control reads to their capturing flop",
          "[cdc][structural][setup][port-reach]") {
    const std::string clock = "create_clock -name clk -period 10 [get_ports clk]\n";
    std::string design, name, dest = "top.q";
    std::vector<std::string> expected;
    SECTION("if enable with a constant load") {
        name = "enable";
        design = R"(
module top(input logic clk, rst_n, en, unused, output logic q);
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q <= 0; else if (en) q <= 1;
endmodule)";
        expected = {"en"};
    }
    SECTION("case selector and data") {
        name = "case";
        design = R"(
module top(input logic clk, input logic [1:0] sel, input logic d, output logic q);
  always_ff @(posedge clk) case (sel) 0: q <= d; default: q <= 0; endcase
endmodule)";
        expected = {"sel", "d"};
    }
    SECTION("function reads a port") {
        design = R"(
module top(input logic clk, d, mask, unused, output logic q, y);
  function automatic logic get(input logic x); return x & d & ($bits(unused) == 1); endfunction
  function automatic logic other(); return unused; endfunction
  assign y = other();
)";
        SECTION("from always_comb") {
            name = "comb_func";
            design += "logic m; always_comb m = get(mask); always_ff @(posedge clk) q <= m;";
        }
        SECTION("from always_ff") {
            name = "ff_func";
            design += "always_ff @(posedge clk) q <= get(mask);";
        }
        design += "endmodule";
        expected = {"d", "mask"};
    }
    SECTION("upward reference in a generate child") {
        name = "hier";
        design = R"(
module leaf(input logic clk, d, output logic q);
  always_ff @(posedge clk) q <= top.d;
endmodule
module top(input logic clk, d, unused, output logic q);
  if (1) begin : g
    leaf u(.clk, .d(unused), .q);
  end
endmodule)";
        expected = {"d"};
        dest = "top.g.u.q";
    }
    SECTION("only the sampled member of the connected interface instance") {
        design = R"(
interface bus_if;
  logic v, unused; modport rx(input v, unused);
endinterface
module leaf(input logic clk, bus_if.rx b, output logic q);
  always_ff @(posedge clk) q <= b.v;
endmodule
module top(input logic clk, d, other_member, other_instance, output logic q);
  bus_if a(), b();
  assign a.v = d;
  assign a.unused = other_member;
  assign b.v = other_instance;
)";
        SECTION("from a top flop") {
            name = "interface";
            design += "always_ff @(posedge clk) q <= a.v;";
        }
        SECTION("from a child modport") {
            name = "modport";
            design += "leaf u(.clk, .b(a), .q);";
            dest = "top.u.q";
        }
        design += "endmodule";
        expected = {"d"};
    }

    const auto run = runCdc("reach_" + name, "top", design, clock);
    CHECK(run.count("Setup_port01") == expected.size());
    std::string constraints = clock;
    for (const auto& port : expected) {
        CAPTURE(port, dest);
        const auto* report = run.find(port, dest);
        CHECK((report && report->rule == "Setup_port01" && report->category == Category::Info));
        constraints += "set_input_delay -clock clk 2 [get_ports " + port + "]\n";
    }
    CHECK(runCdc("reach_delayed_" + name, "top", design, constraints).count("Setup_port01") == 0);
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

namespace {
// spi_host shape: a gated clock-manager output reaches an IP whose clock
// port is only used by children; one child holds a packer register, the
// other an async-FIFO write side. `core_clk` picks which IP clock the
// packer runs on.
std::string gatedClockIp(const std::string& core_clk) {
    return R"(
typedef struct packed { logic clk_io_peri; logic clk_io_div4; } clocks_t;
module prim_clock_gating(input logic clk_i, en_i, output logic clk_o);
  assign clk_o = clk_i & en_i;
endmodule
module clkgen(input logic clk_io_i, en, output clocks_t clocks_o);
  logic [1:0] cnt; logic peri;
  always_ff @(posedge clk_io_i) cnt <= cnt + 1;
  prim_clock_gating u_cg(.clk_i(clk_io_i), .en_i(en), .clk_o(peri));
  assign clocks_o.clk_io_peri = peri;
  assign clocks_o.clk_io_div4 = cnt[1];
endmodule
module packer(input logic clk_i, rst_ni, input logic [7:0] d, output logic [7:0] data_q);
  always_ff @(posedge clk_i or negedge rst_ni) if (!rst_ni) data_q <= '0; else data_q <= d;
endmodule
module core(input logic clk_i, rst_ni, input logic [7:0] d, output logic [7:0] q);
  packer u_packer(.clk_i, .rst_ni, .d, .data_q(q));
endmodule
module fifo(input logic clk_wr_i, input logic [7:0] wdata_i, input logic we, output logic [7:0] rdata);
  logic [7:0] storage;
  always_ff @(posedge clk_wr_i) if (we) storage <= wdata_i;
  assign rdata = storage;
endmodule
module data_cdc(input logic clk_i, clk_core_i, input logic [7:0] core_d, input logic we, output logic [7:0] rd);
  fifo u_rx(.clk_wr_i(clk_core_i), .wdata_i(core_d), .we, .rdata(rd));
endmodule
module ip(input logic clk_i, clk_core_i, rst_ni, input logic [7:0] d, input logic we, output logic [7:0] rd);
  logic [7:0] core_q;
  data_cdc u_data_cdc(.clk_i, .clk_core_i, .core_d(core_q), .we, .rd);
  core u_core(.clk_i()" +
           core_clk +
           R"(), .rst_ni, .d, .q(core_q));
endmodule
module top(input logic clk_io_i, en, rst_ni, input logic [7:0] d, input logic we, output logic [7:0] rd);
  clocks_t clocks;
  clkgen u_clkgen(.clk_io_i, .en, .clocks_o(clocks));
  ip u_ip(.clk_i(clocks.clk_io_div4), .clk_core_i(clocks.clk_io_peri), .rst_ni, .d, .we, .rd);
endmodule
)";
}
} // namespace

TEST_CASE("CDC structural: one gated clock passed through clock-free hierarchy levels is one domain",
          "[cdc][structural][clock]") {
    const auto same = runCdc("gated_clk_same", "top", gatedClockIp("clk_core_i"));
    CHECK(same.find("top.u_ip.u_core.u_packer.data_q", "top.u_ip.u_data_cdc.u_rx.storage") == nullptr);
    CHECK(same.result.violation_count() == 0);

    // The packer on the divided clock still crosses into the FIFO.
    const auto other = runCdc("gated_clk_other", "top", gatedClockIp("clk_i"));
    const auto* crossing = other.find("top.u_ip.u_core.u_packer.data_q", "top.u_ip.u_data_cdc.u_rx.storage");
    REQUIRE(crossing);
    CHECK(crossing->category == Category::Violation);
}

TEST_CASE("CDC traces generated drivers into a module-scope synchronizer", "[cdc][generate_drivers]") {
    std::string driver;
    std::string sampled;
    std::string source_a = "top.a_q";
    SECTION("if-generate local wire") {
        driver = "if (1) begin : g_blk wire gw = a_q & c_q; end";
        sampled = "g_blk.gw";
    }
    SECTION("for-generate local wire with same-named nets in sibling entries") {
        driver = R"(
          for (genvar i = 2; i <= 3; i++) begin : g_for
            logic a_q;
            always_ff @(posedge clk_a) a_q <= a;
            wire src = a_q;
            wire gw = src & c_q;
          end
        )";
        sampled = "g_for[2].gw";
        source_a = "top.g_for[2].a_q";
    }
    SECTION("for-generate assignment to an enclosing net") {
        driver = "wire g; for (genvar i = 0; i < 1; i++) begin : g_for assign g = a_q & c_q; end";
        sampled = "g";
    }
    const auto run = runCdc("generated_driver", "top",
                            R"(
module top(input logic clk_a, clk_b, clk_c, rst_n, a, c, output logic q);
  logic a_q, c_q, s1;
  always_ff @(posedge clk_a) a_q <= a;
  always_ff @(posedge clk_c) c_q <= c;
)" + driver + R"(
  always_ff @(posedge clk_b or negedge rst_n)
    if (!rst_n) {q,s1} <= '0; else {q,s1} <= {s1,)" +
                                sampled + R"(};
endmodule
)");
    CHECK(run.count("Ac_glitch02", Category::Caution) == 2);
    for (const auto& source : {source_a, std::string("top.c_q")}) {
        const auto* crossing = run.find(source, "top.s1");
        REQUIRE(crossing);
        CHECK(crossing->sync_type == sv_cdccheck::SyncType::TwoFF);
    }
}

TEST_CASE("CDC resolves generated driver operands in their declaring scope", "[cdc][generate_drivers]") {
    const auto run = runCdc("generated_driver_scope", "top", R"(
module top(input logic clk_a, clk_b, clk_c, a, c, output logic q);
  logic a_q, c_q;
  always_ff @(posedge clk_a) a_q <= a;
  always_ff @(posedge clk_c) c_q <= c;
  if (1) begin : producer wire gw = a_q & c_q; end
  if (1) begin : consumer
    logic a_q, s1;
    always_ff @(posedge clk_b) a_q <= a;
    always_ff @(posedge clk_b) {q,s1} <= {s1,producer.gw};
  end
endmodule
)");
    CHECK(run.count("Ac_glitch02", Category::Caution) == 2);
    CHECK(run.find("top.a_q", "top.consumer.s1"));
    CHECK(run.find("top.c_q", "top.consumer.s1"));
}

TEST_CASE("CDC identifies the flop clocked by a hierarchical clock mux", "[cdc][generate_drivers]") {
    const auto run = runCdc("generated_clock", "top", R"(
module top(input logic clk_a, clk_b, clk_g, sel, rst_n, d, output logic q, loop_q, safe_q);
  if (1) begin : g_blk wire clk_g = sel ? clk_a : clk_b; end
  for (genvar i = 0; i < 1; i++) begin : g_for wire clk_g = sel ? clk_b : clk_a; end
  always_ff @(posedge g_blk.clk_g or negedge rst_n) if (!rst_n) q <= 0; else q <= d;
  always_ff @(posedge g_for[0].clk_g or negedge rst_n) if (!rst_n) loop_q <= 0; else loop_q <= d;
  always_ff @(posedge clk_g or negedge rst_n) if (!rst_n) safe_q <= 0; else safe_q <= d;
endmodule
)");
    CHECK(run.result.ff_nodes.size() == 3);
    CHECK(run.count("Ac_cdc05", Category::Violation) == 2);
    CHECK(run.find("top.g_blk.clk_g", "top.q"));
    CHECK(run.find("top.g_for[0].clk_g", "top.loop_q"));
}

TEST_CASE("CDC keeps the generate label and elaborated index on crossing endpoints", "[cdc][generate_drivers]") {
    const auto run = runCdc("generated_paths", "top", R"(
module sink(input logic clk_b, d, output logic q);
  always_ff @(posedge clk_b) q <= d;
endmodule
module top(input logic clk_a, clk_b, d, output logic [2:1] q);
  for (genvar i = 2; i >= 1; i--) begin : g_for
    logic src;
    always_ff @(posedge clk_a) src <= d;
    sink u_sink(.clk_b, .d(src), .q(q[i]));
  end
endmodule
)");
    for (const auto* path : {"top.g_for[2]", "top.g_for[1]"}) {
        REQUIRE(run.find(std::string(path) + ".src", std::string(path) + ".u_sink.q"));
    }
}

TEST_CASE("CDC case analysis follows only the selected SRAM clock through an explicitly open gate",
          "[cdc][structural][case_analysis]") {
    const std::string rtl = R"(
module prim_clock_mux2(input logic clk0_i, clk1_i, sel_i, output logic clk_o);
  assign clk_o = sel_i ? clk1_i : clk0_i;
endmodule
module prim_clock_gating(input logic clk_i, en_i, test_en_i, output logic clk_o);
  logic en_latch;
  always_latch if (!clk_i) en_latch = en_i | test_en_i;
  assign clk_o = clk_i & en_latch;
endmodule
module top(input logic clk_spi, clk_bus, clk_scan, cfg, scan, en, d,
           output logic q, other, direct);
  logic a, b, muxed, scanned, sram_clk;
  prim_clock_mux2 u_fw(clk_spi, clk_bus, cfg, muxed);
  prim_clock_mux2 u_scan(muxed, clk_scan, scan, scanned);
  prim_clock_gating u_gate(scanned, en, scan, sram_clk);
  always_ff @(posedge clk_bus) a <= d;
  always_ff @(posedge clk_spi) b <= d;
  always_ff @(posedge sram_clk) q <= a;
  always_ff @(posedge sram_clk) other <= b;
  always_ff @(posedge muxed) direct <= a;
endmodule
)";
    const std::string fw = "set_case_analysis 1 [get_pins u_fw/sel_i]\n";
    const std::string scan = "set_case_analysis 0 [get_pins top.u_scan.sel_i]\n";
    const std::string gate = "set_case_analysis 1 [get_pins u_gate/en_i]\n";
    auto check = [&](const std::string& sdc, bool directCrossing, bool sramCrossing) {
        CAPTURE(sdc);
        const auto run = runCdc("case_analysis_sram", "top", rtl, sdc);
        CHECK((run.find("top.a", "top.direct") != nullptr) == directCrossing);
        CHECK((run.find("top.a", "top.q") != nullptr) == sramCrossing);
        CHECK(run.find("top.b", "top.other") != nullptr);
    };
    check("", true, true);
    check(fw, false, true);
    check(fw + scan, false, true);
    check(fw + gate, false, true);
    check(fw + scan + gate, false, false);
    check(fw + scan + "set_case_analysis 0 [get_pins u_gate/en_i]\n", false, true);
    const auto spi =
        runCdc("case_analysis_spi", "top", rtl, "set_case_analysis 0 [get_pins u_fw/sel_i]\n" + scan + gate);
    CHECK(spi.find("top.a", "top.q"));
    CHECK_FALSE(spi.find("top.b", "top.other"));
    check("set_case_analysis 1 [get_ports {cfg}]\n" + scan + gate, false, false);
    check("set_case_analysis 0 [get_pins u_fw/sel_i]\n", true, true);
    check(fw + "set_case_analysis 1 [get_ports scan]\n" + gate, false, true);
    check(fw + "set_case_analysis 0 [get_pins top/u_fw/sel_i]\n" + scan + gate, true, true);
    check(fw + "set_case_analysis 0 [get_ports cfg]\n" + scan + gate, true, true);
    for (const auto* invalid :
         {"set_case_analysis x [get_pins u_fw/sel_i]", "set_case_analysis 1 [get_pins */sel_i]",
          "set_case_analysis 1 [get_pins sel_i]", "set_case_analysis 1 [get_ports u_fw/sel_i]",
          "set_case_analysis 1 [get_pins typo/sel_i]", "set_case_analysis 1 [get_pins {u_fw/sel_i u_scan/sel_i}]"}) {
        check(std::string(invalid) + "\n" + scan + gate, true, true);
    }
}

TEST_CASE("CDC case analysis keeps sibling clock mux hazards and rejects scalar tie-off conflicts",
          "[cdc][structural][case_analysis]") {
    const std::string rtl = R"(
module capture(input logic clk_a, clk_b, sel, d, output logic q);
  wire mux_clk = sel ? clk_a : clk_b;
  always_ff @(posedge mux_clk) q <= d;
endmodule
module top(input logic clk_a, clk_b, mode, d, output logic q1, q2, q3);
  logic a;
  always_ff @(posedge clk_a) a <= d;
  capture u1(clk_a, clk_b, mode, a, q1);
  capture u2(clk_a, clk_b, mode, a, q2);
  capture u3(clk_a, clk_b, ~1'b1, a, q3);
endmodule
)";
    const auto base = runCdc("case_siblings", "top", rtl);
    const auto mode = runCdc("case_siblings", "top", rtl,
                             "set_case_analysis 1 [get_pins top/u1/sel]\n"
                             "set_case_analysis 1 [get_pins top/u3/sel]\n");
    CHECK(base.find("top.a", "top.u1.q"));
    CHECK_FALSE(mode.find("top.a", "top.u1.q"));
    CHECK(mode.find("top.a", "top.u2.q"));
    CHECK(mode.find("top.a", "top.u3.q"));
    CHECK(mode.count("Ac_cdc05") == base.count("Ac_cdc05") - 1);
}
