// A pair of TL-UL writes straddles the same request on the original power manager.
module bus_check import tlul_pkg::*; import pwrmgr_reg_pkg::*; (
    input logic clk_i, clk_slow_i, rst_ni, late,
    input logic [1:0] bank,
    input logic [2:0] command,
    output logic ok
);
  tl_h2d_t req, bus;
  tl_d2h_t rsp;
  logic [5:0] offset;
  logic [6:0] data_check;
  logic [31:0] data;
  logic [11:0] mask;
  always_comb begin
    case (bank)
      0: begin offset = PWRMGR_WAKEUP_EN_OFFSET; data = 'h1f; mask = 'h01f; end
      1: begin offset = PWRMGR_RESET_EN_OFFSET; data = 3; mask = 'h060; end
      default: begin offset = PWRMGR_CONTROL_OFFSET; data = 'h170; mask = 'hf80; end
    endcase
    req = TL_H2D_DEFAULT;
    req.a_opcode = PutFullData;
    req.a_size = 2;
    req.a_mask = '1;
    req.a_user = TL_A_USER_DEFAULT;
    req.a_valid = (command == 1 || command == 3 ||
                   (command == 2 && !late) || (command == 4 && late));
    req.a_address = top_earlgrey_pkg::TOP_EARLGREY_PWRMGR_AON_BASE_ADDR |
                    (command == 1 ? 32'(PWRMGR_CONTROL_OFFSET) :
                     command == 3 ? 32'(PWRMGR_CFG_CDC_SYNC_OFFSET) : 32'(offset));
    // Match the source to the receiver's reset value before the experiment.
    req.a_data = command == 1 ? 'h80 : command == 3 ? 1 : data;
  end
  tl_h2d_t checked;
  always_comb begin
    checked = req;
    checked.a_user.data_intg = data_check;
  end
  logic [56:0] unused;
  prim_secded_64_57_enc enc(.data_i(57'(req.a_data)), .data_o({data_check, unused}));
  tlul_cmd_intg_gen gen_cmd(.tl_i(checked), .tl_o(bus));
  pwrmgr u(.clk_i, .clk_slow_i, .rst_ni, .rst_slow_ni(rst_ni), .tl_i(bus), .tl_o(rsp),
           .pwr_ast_i('0), .pwr_rst_i('0), .pwr_clk_i('0), .pwr_otp_i('0), .pwr_lc_i('0),
           .pwr_flash_i('0), .pwr_cpu_i('0), .wakeups_i('0), .rstreqs_i('0),
           .rom_ctrl_i('0), .esc_rst_tx_i('0),
           .pwr_ast_o(), .pwr_rst_o(), .pwr_clk_o(), .pwr_otp_o(), .pwr_lc_o(),
           .fetch_en_o(), .strap_o(), .low_power_o(), .esc_rst_rx_o(), .intr_wakeup_o());

  wire [11:0] source = {u.i_cdc.usb_clk_en_active_i, u.i_cdc.usb_clk_en_lp_i,
      u.i_cdc.core_clk_en_i, u.i_cdc.io_clk_en_i, u.i_cdc.main_pd_ni,
      u.i_cdc.reset_en_i, u.i_cdc.wakeup_en_i};
  wire [11:0] dest = {u.i_cdc.slow_usb_clk_en_active_o, u.i_cdc.slow_usb_clk_en_lp_o,
      u.i_cdc.slow_core_clk_en_o, u.i_cdc.slow_io_clk_en_o, u.i_cdc.slow_main_pd_no,
      u.i_cdc.slow_reset_en_o, u.i_cdc.slow_wakeup_en_o};

  logic [3:0] writes, responses;
  logic bad;
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      writes <= 0;
      responses <= 0;
      bad <= 0;
    end else begin
      if (req.a_valid && rsp.a_ready) writes <= writes + 1;
      if (rsp.d_valid && req.d_ready) responses <= responses + 1;
      if ((rsp.d_valid && (rsp.d_error || rsp.d_opcode != AccessAck)) ||
          (req.a_valid && !rsp.a_ready) ||
          (req.a_valid && command == 4 && !u.reg2hw.cfg_cdc_sync.q)) bad <= 1;
    end
  end
  logic [11:0] sample, delta, old_dest;
  logic loaded;
  always_ff @(posedge clk_slow_i) begin
    sample <= source;
    delta <= sample ^ source;
    old_dest <= dest;
    loaded <= u.i_cdc.slow_cdc_sync;
  end
  assign ok = writes == 3 && responses == 3 && !bad && loaded &&
              (old_dest ^ dest) == mask && source == dest && delta == (late ? mask : 0);
endmodule
