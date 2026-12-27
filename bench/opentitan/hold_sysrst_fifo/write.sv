module write_control (
  input logic clk, rst_n, write,
  output logic accepted, ack
);
  import tlul_pkg::*;
  tl_h2d_t req;
  tl_d2h_t rsp;

  always_comb begin
    req = TL_H2D_DEFAULT;
    req.a_valid = write;
    req.a_opcode = PutFullData;
    req.a_size = 2;
    req.a_address = 32'h30;
    req.a_mask = '1;
    req.a_data = 32'h1234;
    req.a_user = TL_A_USER_DEFAULT;
    req.a_user.cmd_intg = get_cmd_intg(req);
    req.a_user.data_intg = get_data_intg(req.a_data);
  end
  assign accepted = req.a_valid & rsp.a_ready;
  assign ack = rsp.d_valid & (rsp.d_opcode == AccessAck) & !rsp.d_error;

  sysrst_ctrl dut (
    .clk_i(clk), .clk_aon_i(clk), .rst_ni(rst_n), .rst_aon_ni(rst_n),
    .tl_i(req), .tl_o(rsp), .cio_ac_present_i(1'b0), .cio_ec_rst_in_l_i(1'b1),
    .cio_key0_in_i(1'b1), .cio_key1_in_i(1'b1), .cio_key2_in_i(1'b1), .cio_pwrb_in_i(1'b1),
    .gsc_wk_o(), .gsc_rst_o(), .intr_sysrst_ctrl_o(),
    .cio_bat_disable_o(), .cio_ec_rst_out_l_o(), .cio_pwrb_out_o(),
    .cio_key0_out_o(), .cio_key1_out_o(), .cio_key2_out_o(),
    .cio_bat_disable_en_o(), .cio_ec_rst_out_l_en_o(), .cio_pwrb_out_en_o(),
    .cio_key0_out_en_o(), .cio_key1_out_en_o(), .cio_key2_out_en_o()
  );
endmodule
