module usb(input logic clk_i, rst_ni, output logic [1:0] capture, start, trigger, immediate, following);
  localparam logic [31:0] Out = 32'b01010100010100001010101010100101;
  localparam logic [31:0] Data = 32'b01010100001101101010101010101010;
  localparam logic [84:0] DP = {8'hff, Out, 2'b00, 5'h1f, Data, 2'b00, 4'hf};
  localparam logic [84:0] DN = {8'h00, ~Out, 2'b00, 5'h00, ~Data, 2'b00, 4'h0};
  logic [8:0] step;
  always_ff @(posedge clk_i) if(!rst_ni) step <= 0; else step <= step + 1'b1;

  for (genvar i=0; i<2; i++) begin : g
    usb_fs_nb_pe #(.NumOutEps(12), .NumInEps(12), .MaxPktSizeByte(64)) u (
      .clk_48mhz_i(clk_i), .rst_ni, .link_reset_i(1'b0),
      .dev_addr_i('0), .cfg_eop_single_bit_i(i || step < 323),
      .cfg_rx_differential_i('0), .tx_osc_test_mode_i('0), .data_toggle_clear_i('0),
      .out_ep_full_i('0), .out_ep_stall_i('0), .out_ep_iso_i('0), .in_ep_stall_i('0),
      .in_ep_has_data_i('0), .in_ep_data_i('0), .in_ep_data_done_i('0), .in_ep_iso_i('0),
      .usb_d_i('0), .usb_dp_i(DP[84-step[8:2]]), .usb_dn_i(DN[84-step[8:2]]));
    assign capture[i] = u.u_usb_fs_tx.byte_strobe_q;
    assign start[i] = u.tx_pkt_start;
  end
  always_ff @(posedge clk_i) begin
    if (step == 323) trigger <= start;
    if (step == 324) immediate <= capture;
    if (step == 325) following <= capture;
  end
endmodule
