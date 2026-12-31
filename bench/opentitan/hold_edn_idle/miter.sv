module miter (
  input wire reg_we, error, hit, enable_wd, available, dst_req, clear,
  input wire [1:0] requests, mask,
  input wire [13:0] q,
  output wire edn_ack_i, reset_state, edn_reset_state, preserved, enable_d
);
  wire [13:0] d, ad;
  dut control (.*);
  assign reset_state = q == ad;
  assign edn_reset_state = q[8:0] == ad[8:0];
  assign preserved = d == ad;
  assign enable_d = d[0];
endmodule
