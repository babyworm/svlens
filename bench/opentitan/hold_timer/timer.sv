// Reduced Earlgrey timer after configuration. No TL writes, compare
// updates or software test pulses. Only a hardware tick can set pending.
module timer(input logic clk_i, rst_ni, enable,
             output logic [63:0] mtime, output logic expired, pending, irq);
  logic tick, de, next_pending;
  logic [63:0] mtime_d;
  logic [63:0] mtimecmp [1];
  assign mtimecmp[0] = 64'd1;
  timer_core #(.N(1)) u_core (
      .clk_i, .rst_ni, .active(1'b1), .prescaler(12'd0), .step(8'd1),
      .tick, .mtime, .mtime_d, .mtimecmp, .intr(expired));
  prim_subreg #(.DW(64), .SWACCESS("RW")) u_time (
      .clk_i, .rst_ni, .we(1'b0), .wd('0), .de(tick), .d(mtime_d), .q(mtime), .qe(), .qs());
  prim_subreg #(.DW(1), .SWACCESS("W1C")) u_state (
      .clk_i, .rst_ni, .we(1'b0), .wd('0), .de, .d(next_pending), .q(pending), .qe(), .qs());
  prim_intr_hw #(.Width(1)) u_intr_hw (
      .clk_i, .rst_ni, .event_intr_i(expired), .reg2hw_intr_enable_q_i(enable),
      .reg2hw_intr_test_q_i('0), .reg2hw_intr_test_qe_i(1'b0), .reg2hw_intr_state_q_i(pending),
      .hw2reg_intr_state_de_o(de), .hw2reg_intr_state_d_o(next_pending), .intr_o(irq));
endmodule
