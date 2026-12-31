`timescale 1ns/1ps

// The DUT is the elaborated Earlgrey cone. No internal clock enable,
// power-up request, reset release or USB state is driven by this bench.
module replay;
  string mode;
  integer phase, high;
  logic clk_aon_i = 0, clk_main_i = 0, clk_io_i = 0, clk_usb_i = 0;
  bit rst_ni = 1, run_io = 1, run_usb = 1, vbus, observing;
  logic [4:0] pwrmgr_ast_rsp_i = 0;
  logic [1:0] pwr_otp_i = 1, pwr_lc_i = 1, rom_ctrl_i = 0;
  wire [6:0] pwrmgr_ast_req_o;
  wire [4:0] fast_state;
  wire [3:0] slow_state, fetch_en_o;
  wire [1:0] rst_sys_src_n, rst_lc_src_n;
  wire clk_fast, rst_fast_n, rst_slow_ni, slow_req_pwrup, req_pwrup, pwr_clk_o;
  wire pwr_lc_o, pwr_otp_o, low_power_o, low_power_hint, strap_o;
  wire clk_status, clk_usb_en, clk_io_div4_en, clk_main_en, clk_io_en, clk_io_div2_en;
  wire clk_usb_peri_sw_en, clk_io_div4_peri_sw_en;
  wire clk_sys, clk_usb, rst_sys_n, rst_usb_n, usb_we, clk_we, pwr_we;
  wire power, link_reset, sof, usb_mem_req;
  wire [2:0] link_q, first_q, second_q;
  wire [4:0] roots = {clk_main_en, clk_io_en, clk_io_div2_en, clk_io_div4_en, clk_usb_en};
  wire [1:0] reset_n = {rst_usb_n, rst_sys_n};
  wire [23:0] dio_in_i = {10'b0, vbus, 1'b1, 4'b0011, 8'b0};
  integer straps = 0, boot_u = 0, boot_s = 0;

  dut x(.scan_rst_ni(1'b1), .scanmode_i(4'b0101), .ast_clk_byp_ack_i(4'b0101),
        .pwr_flash_i(1'b1), .pwr_cpu_i(1'b0), .esc_rst_tx_i(2'b01), .cpu_i(2'b0),
        .wakeups_i(5'b0), .rstreqs_i(2'b0), .pwr_tl(107'b0), .clk_tl(107'b0),
        .rst_tl(107'b0), .usb_tl(107'b0), .*);

  // Fixed frequency ratios. Only AON runs before the AST requests.
  initial begin #9; forever #24000 clk_aon_i = !clk_aon_i; end
  initial begin
    #3;
    forever begin
      #48 clk_main_i = pwrmgr_ast_req_o[2];
      #48 clk_main_i = 0;
    end
  end
  initial forever begin
    #50 clk_io_i = pwrmgr_ast_req_o[1] && run_io;
    #50 clk_io_i = 0;
  end
  initial begin
    wait (phase > 0);
    #(phase);
    forever begin
      #100 clk_usb_i = pwrmgr_ast_req_o[0] && run_usb;
      #100 clk_usb_i = 0;
    end
  end

  always @(negedge clk_aon_i) if (rst_ni)
    pwrmgr_ast_rsp_i <= {pwrmgr_ast_req_o[3:1], pwrmgr_ast_req_o[0] && mode != "wait_valid",
                         pwrmgr_ast_req_o[6] && mode != "wait_main"};
  always @(negedge clk_fast) if (rst_ni) begin
    if (pwr_otp_o && mode != "wait_otp") pwr_otp_i <= 3;
    if (pwr_lc_o && mode != "wait_lc") pwr_lc_i <= 3;
    if (rst_sys_n && mode != "wait_rom") rom_ctrl_i <= 3;
  end
  always @(posedge strap_o) if (rst_fast_n) straps = straps + 1;

  always @(posedge rst_sys_src_n[1]) begin
    if ({roots, clk_status, rst_lc_src_n, pwr_otp_i, pwr_lc_i} !== '1 || straps != 1)
      $fatal(1, "Source reset released before startup handshakes");
    $display("P %0d", $time);
  end
  always @(posedge rst_usb_n) $display("RU %0d", $time);
  always @(posedge rst_sys_n) $display("RS %0d", $time);

  // Read reset before the NBA update so the release edge itself is excluded.
  always @(posedge clk_usb) if (rst_usb_n && boot_s < 4) boot_u = boot_u + 1;
  always @(posedge clk_sys) if (rst_sys_n && boot_s < 4) begin
    boot_s = boot_s + 1;
    if (boot_u != 2*boot_s + 2) $fatal(1, "Unexpected startup clock order");
  end

  // SGDC operating conditions are checked only after release. Boot includes
  // low power and a real strap pulse before the data-hold window.
  wire [6:0] quiet = {usb_we, clk_we, pwr_we, low_power_hint, link_reset, sof, usb_mem_req};
  wire [20:0] controls = {roots, clk_status, reset_n, fast_state, slow_state, fetch_en_o};
  logic [20:0] settled;
  always @(observing, controls, quiet, strap_o, low_power_o)
    if (observing && (controls !== settled || strap_o !== 0 ||
        (reset_n == 3 && ({quiet, low_power_o} !== '0 || clk_main_en !== 1))))
      $fatal(1, "Unstable or unsupported observation window");

  // Strobe after the nonblocking assignments. No USB and system rising
  // edges coincide in these profiles.
  always @(posedge clk_usb) if (observing)
    $strobe("U %0d %0d %0d %0d", $time, vbus, power, link_q);
  always @(posedge clk_sys) if (observing)
    $strobe("S %0d %0d %0d", $time, first_q, second_q);

  initial begin
    if (!$value$plusargs("mode=%s", mode) || !$value$plusargs("phase=%d", phase) ||
        !$value$plusargs("high=%d", high)) $fatal(1, "Missing profile");
    $dumpfile({mode, ".vcd"});
    $dumpvars(1, replay);
    run_usb = mode != "no_usb_edges";
    #5 rst_ni = 0;
    repeat (3) @(negedge clk_aon_i);
    #11 rst_ni = 1;
    repeat (61) @(negedge clk_aon_i);
    if (mode == "stop_usb") run_usb = 0;
    if (mode == "stop_io") run_io = 0;
    @(negedge clk_aon_i);
    // Align the 15th USB edge two time units either side of sample 8.
    #212;
    if (boot_s != (reset_n == 3 ? 4 : 0)) $fatal(1, "Incomplete startup");
    settled = controls;
    observing = 1;
    $display("START %0d %0d %0d %b %b %b %b %0d", $time, slow_state, fast_state,
             roots, clk_status, reset_n, fetch_en_o, straps);
    fork
      begin #1200 vbus = 1; #(200*high) vbus = 0; end
      if (mode == "pause_io") begin #2600 run_io = 0; #1600 run_io = 1; end
      #4800;
    join
    $display("END %0d", $time);
    $finish;
  end
endmodule
