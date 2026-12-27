// Replay one capture with the same state and controls in both copies.
// Only one asynchronous source can differ between them.
module miter(
  input [35:0] q,
  input reg_we, reg_error,
  input [`AW-1:0] reg_addr,
  input [31:0] reg_wdata,
  input event_link_reset, setup_received, set_sent,
  input event_q,
  input [3:0] in_ep, out_ep,
  input [1:0] select,
  input [3:0] alt,
  output valid,
  output [35:0] d, other, changed
);
  dut a(.d(d), .*);
  dut b(.event_q(select == 0 ? alt[0] : event_q),
        .in_ep(select == 1 ? alt : in_ep),
        .out_ep(select == 2 ? alt : out_ep),
        .d(other), .*);
  assign valid = in_ep < 4'd12 && out_ep < 4'd12 && (select == 0 || alt < 4'd12);
  assign changed = d ^ other;
endmodule
