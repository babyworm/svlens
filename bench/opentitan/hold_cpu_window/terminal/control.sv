// This cut leaves PWR side inputs and the initial flops unconstrained.
// Only PWR and the reset request share the modeled IO/4 step.
module control (
    input logic clk_i, clk_main_i, power_n, local_rst_n, scan, scan_rst_ni,
    input logic req_up, ack_down, low_entry, main_pd_n, clk_status,
    input logic [2:0] reset_reqs,
    input pwrmgr_pkg::pwrup_cause_e wake,
    input pwrmgr_pkg::pwr_rst_rsp_t feedback,
    input logic otp_done, otp_idle, lc_done, lc_idle, flash_idle, rom_done, rom_good,
    input logic ndm, reg_we, reg_error, cpu_regwen_qs,
    input logic [5:0] reg_addr,
    input logic [31:0] reg_wdata,
    output wire inv, rv, low_power, sys_src, cpu_up, capture
);
    import rstmgr_pkg::*;
    pwrmgr_pkg::pwr_rst_req_t pwr_i;
    pwrmgr_pkg::pwr_rst_rsp_t pwr_o;
    pwrmgr_fsm power (
        .clk_i, .rst_ni(power_n), .clk_slow_i(1'b0), .rst_slow_ni(1'b1),
        .req_pwrup_i(req_up), .pwrup_cause_i(wake), .ack_pwrdn_i(ack_down),
        .low_power_entry_i(low_entry), .main_pd_ni(main_pd_n), .reset_reqs_i(reset_reqs),
        .pwr_rst_o(pwr_i), .pwr_rst_i(feedback), .ips_clk_en_o(), .clk_en_status_i(clk_status),
        .otp_done_i(otp_done), .otp_idle_i(otp_idle), .lc_done_i(lc_done), .lc_idle_i(lc_idle),
        .flash_idle_i(flash_idle), .rom_ctrl_done_i(rom_done), .rom_ctrl_good_i(rom_good),
        .low_power_o(low_power), .ack_pwrup_o(), .req_pwrdn_o(), .wkup_o(),
        .fall_through_o(), .abort_o(), .clr_hint_o(), .clr_cfg_lock_o(),
        .otp_init_o(), .lc_init_o(), .strap_o(), .fetch_en_o()
    );

    // The control queries stop at the slot enable and ignore the payload.
    wire rst_ni = 1;
    wire [127:0] cpu_dump_i = 0;
    wire [31:0] stored;
    wire lc_ctrl_pkg::lc_tx_t rst_ctrl_scanmode = scan ? lc_ctrl_pkg::On : lc_ctrl_pkg::Off;
    wire rstmgr_cpu_t cpu_i = '{rst_cpu_n: cpu_up, ndmreset_req: ndm};
    wire [6:0] addr_hit = {reg_addr == 6'h18, 6'b0};
    wire cpu_info_ctrl_en_we, cpu_info_ctrl_en_wd, cpu_info_ctrl_en_qs;
    wire armed, clear_en, clear_data;
    `include "reset.svh"
    `include "leaf.svh"
    assign capture = u_cpu_info.dump_capture_i;
    assign rv = u_sys_src.rst_req_i[1];
    assign sys_src = pwr_o.rst_sys_src_n[1];

    // Low-power preparation must carry the low flag into the next state.
    wire [4:0] ps = power.state_q;
    wire [1:0] cause = pwr_i.reset_cause;
    wire syq = pwr_i.rst_sys_req[1];
    assign inv = (cause != pwrmgr_pkg::HwReq || syq) &&
                 (cause != pwrmgr_pkg::LowPwrEntry || low_power) &&
                 (ps != pwrmgr_pkg::FastPwrStateDisClks || cause != pwrmgr_pkg::LowPwrEntry) &&
                 (ps < pwrmgr_pkg::FastPwrStateFallThrough ||
                  ps > pwrmgr_pkg::FastPwrStateLowPowerPrep || low_power);
endmodule
