module top(input logic a, output logic y);
  logic r;
  always_comb r = 1'b1;
  assign y = r & a;
endmodule
