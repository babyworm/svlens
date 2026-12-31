// One model step is one rising edge of ungated IO/4.
// Each controller starts in reset and can release independently.
module cpu (
    input logic clk_i, release_power, release_clock, release_local,
    input logic [1:0] ticks,
    input logic [2:0] other_roots, reset_reqs,
    input logic req_up, ack_down, low_entry, main_pd_n,
    input logic otp_done, otp_idle, lc_done, lc_idle, flash_idle, rom_done, rom_good,
    input logic ndm, reg_we, reg_error, cpu_regwen_qs, ready_i,
    input logic [5:0] reg_addr,
    input logic [31:0] reg_wdata,
    output wire bad
);
    import rstmgr_pkg::*;
    logic power_n = 0, clock_n = 0, local_rst_n = 0, rst_ni = 0;
    always_ff @(posedge clk_i) begin
        power_n <= power_n | release_power;
        clock_n <= clock_n | release_clock;
        local_rst_n <= local_rst_n | release_local;
        rst_ni <= 1;
    end
    pwrmgr_pkg::pwr_rst_req_t pwr_i;
    pwrmgr_pkg::pwr_rst_rsp_t pwr_o;
    wire ip, low_power, clk_status;
    pwrmgr_fsm power (
        .clk_i, .rst_ni(power_n), .clk_slow_i(1'b0), .rst_slow_ni(1'b1),
        .req_pwrup_i(req_up), .pwrup_cause_i(pwrmgr_pkg::Por), .ack_pwrdn_i(ack_down),
        .low_power_entry_i(low_entry), .main_pd_ni(main_pd_n), .reset_reqs_i(reset_reqs),
        .pwr_rst_o(pwr_i), .pwr_rst_i(pwr_o), .ips_clk_en_o(ip), .clk_en_status_i(clk_status),
        .otp_done_i(otp_done), .otp_idle_i(otp_idle), .lc_done_i(lc_done), .lc_idle_i(lc_idle),
        .flash_idle_i(flash_idle), .rom_ctrl_done_i(rom_done), .rom_ctrl_good_i(rom_good),
        .low_power_o(low_power), .ack_pwrup_o(), .req_pwrdn_o(), .wkup_o(),
        .fall_through_o(), .abort_o(), .clr_hint_o(), .clr_cfg_lock_o(),
        .otp_init_o(), .lc_init_o(), .strap_o(), .fetch_en_o()
    );
    (* keep *) wire [4:0] ps = power.state_q;
    (* keep *) wire [1:0] cause = pwr_i.reset_cause;

    // While IP request and reset source are constant between IO samples,
    // two raw MAIN edges suffice to replace both stages of each synchronizer.
    logic g1 = 0, g2 = 0, c1 = 0, c2 = 0;
    wire gate1 = power_n && (ticks == 0 ? g1 : ip);
    wire clk_main_en = power_n && (ticks == 0 ? g2 : ticks == 1 ? g1 : ip);
    (* keep *) wire sys_src = pwr_o.rst_sys_src_n[1];
    wire cpu1 = sys_src && (ticks == 0 ? c1 : 1'b1);
    wire cpu_up = sys_src && (ticks == 0 ? c2 : ticks == 1 ? c1 : 1'b1);
    always_ff @(posedge clk_i) begin
        g1 <= gate1;
        g2 <= clk_main_en;
        c1 <= cpu1;
        c2 <= cpu_up;
    end
    wire clk_io_div4_en;
    prim_flop_2sync #(.Width(1)) io_gate (
        .clk_i, .rst_ni(clock_n), .d_i(ip), .q_o(clk_io_div4_en)
    );
    status_filter status (
        .clk_i, .rst_ni(clock_n), .clk_main_en, .clk_io_div4_en,
        .clk_io_en(other_roots[0]), .clk_io_div2_en(other_roots[1]),
        .clk_usb_en(other_roots[2]), .clk_status
    );

    // One eligible noncoincident CPU edge can accept an uncompressed fetch.
    // Leave the initial PC unconstrained, as in the actual unreset FF.
    logic [31:1] output_addr_q;
    wire output_addr_en, addr_incr_two;
    wire [31:1] output_addr_incr, output_addr_d;
    wire branch_or_mispredict = 0, branch_i = 0, branch_mispredict_i = 0;
    wire [31:0] addr_i = 0, branch_mispredict_addr = 0;
    wire valid_o = 1, output_compressed = 0, err_o = 0;
    `include "pc.svh"
    (* keep *) wire eligible = ticks != 0 && g2 && c2 && cpu_up;
    wire [31:1] updated = eligible && output_addr_en ? output_addr_d : output_addr_q;
    (* keep *) wire [31:0] before_pc = {output_addr_q, 1'b0}, incoming = {updated, 1'b0};
    always_ff @(posedge clk_i) output_addr_q <= updated;
    wire [127:0] cpu_dump_i = {32'b0, incoming, 64'b0};
    (* keep *) wire [31:0] stored;

    wire scan_rst_ni = 1;
    wire lc_ctrl_pkg::lc_tx_t rst_ctrl_scanmode = lc_ctrl_pkg::Off;
    wire rstmgr_cpu_t cpu_i = '{rst_cpu_n: cpu_up, ndmreset_req: ndm};
    wire [6:0] addr_hit = {reg_addr == 6'h18, 6'b0};
    wire cpu_info_ctrl_en_we, cpu_info_ctrl_en_wd, cpu_info_ctrl_en_qs;
    wire armed, clear_en, clear_data;
    `include "reset.svh"
    (* keep *) wire capture = u_cpu_info.dump_capture_i;
    (* keep *) wire active = ps == pwrmgr_pkg::FastPwrStateActive && cause == pwrmgr_pkg::ResetNone && clk_status && cpu_up && !low_power && !first_reset;
    (* keep *) wire other_open = other_roots == {3{ip}};
    wire observed = !low_power && cpu_up && !ndmreset_req_q;
    // Before the first HwReq sample, DisClks, NvmShutDown and ResetPrep
    // have each driven ip low for an interval. A later restart resets CPU.
    logic [1:0] prev_ticks = 0, older_ticks = 0, prev_ip = 0;
    always_ff @(posedge clk_i) begin
        prev_ticks <= ticks;
        older_ticks <= prev_ticks;
        prev_ip <= {prev_ip[0], ip};
    end
    (* keep *) wire [3:0] recent_ticks = {2'b0, ticks} + prev_ticks + older_ticks;
    wire enough = ip || (clk_main_en && recent_ticks >= 2);
    assign bad = (observed && enough && (dump_capture || capture)) ||
                 (cause == pwrmgr_pkg::HwReq && cpu_up && (ip || |prev_ip)) ||
                 (cause == pwrmgr_pkg::LowPwrEntry && !low_power) ||
                 (capture != (armed && dump_capture));
endmodule

module status_filter (
    input wire clk_i, rst_ni, clk_main_en, clk_io_div4_en, clk_io_en, clk_io_div2_en, clk_usb_en,
    output logic clk_status
);
    `include "status.svh"
endmodule
