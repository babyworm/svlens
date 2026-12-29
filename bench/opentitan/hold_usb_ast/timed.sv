`timescale 1ns/1ps

// The runner generates all three includes in a temporary directory.
module replay;
  string mode;
  bit vbus, observing;
  wire rst_ni, clk_io_i, clk_main_i, clk_aon_i, clk_usb_i;
  wire [4:0] pwrmgr_ast_rsp_i;
  `include "dut_pins.svh"

  // Only the external POR stimulus differs between these two initializations.
`ifdef STATIC_PAD
  logic por_ni = 0;
`else
  logic por_ni;
  initial #0 por_ni = 0;
`endif

  wire vcc_supp_i = 1, vcaon_supp_i = 1, vcmain_supp_i = 1;
  wire vioa_supp_i = 1, viob_supp_i = 1;
  wire main_pd_ni = pwrmgr_ast_req_o[6], main_env_iso_en_i = pwrmgr_ast_req_o[5];
  wire [1:0] otp_power_seq_i = 0;
  wire [1:0] otp_power_seq_h_o;
  wire clk_src_sys_en_i = pwrmgr_ast_req_o[2];
  wire clk_src_io_en_i = pwrmgr_ast_req_o[1];
  wire clk_src_usb_en_i = pwrmgr_ast_req_o[0];
  wire clk_src_sys_jen_i = 0, usb_ref_val_i = 0, usb_ref_pulse_i = 0;
  wire clk_src_sys_o, clk_src_io_o, clk_src_usb_o, clk_src_aon_o;
  wire clk_src_aon_val_o, clk_src_sys_val_o, clk_src_io_val_o, clk_src_usb_val_o;
  wire vcaon_pok_o, vcmain_pok_o, vioa_pok_o, viob_pok_o, scan_reset_no;
  wire flash_power_down_h_o, flash_power_ready_h_o;
  `include "ast_power.svh"

  assign {clk_main_i, clk_io_i, clk_usb_i, clk_aon_i} =
         {clk_src_sys_o, clk_src_io_o, clk_src_usb_o, clk_src_aon_o};
  assign rst_ni = vcaon_pok_o;
  assign pwrmgr_ast_rsp_i = {clk_src_aon_val_o, clk_src_sys_val_o, clk_src_io_val_o,
                             clk_src_usb_val_o, vcmain_pok_o};
  `include "boot_checks.svh"

  always @(posedge clk_usb)
    if (rst_usb_n && sof !== 0) $fatal(1, "A frame invalidates the quiet USB reference assumption");
  always @(posedge clk_sys)
    if (rst_sys_n && {usb_we, clk_we, pwr_we} !== 0) $fatal(1, "Unexpected CSR write");

  // Keep the original nominal stimulus duration, including when USB drifts.
  initial begin
    if (!$value$plusargs("mode=%s", mode)) $fatal(1, "Missing profile");
    $dumpfile({mode, ".vcd"});
    $dumpvars(1, replay);
    // Do not count X-to-zero at time zero as a falling clock edge.
    @(posedge clk_aon_i);
    repeat (3) @(negedge clk_aon_i);
    #1.146 por_ni = 1;
    @(posedge rst_ni);
    repeat (62) @(negedge clk_aon_i);
    #22.083;
    settled = controls;
    observing = 1;
    fork
      begin
        #125 vbus = mode != "quiet";
        if (mode == "short") #104.167 vbus = 0;
        else #125 vbus = 0;
      end
      #500;
    join
    $finish;
  end
  initial #450000 $fatal(1, "Timed AST boot did not complete");
endmodule
