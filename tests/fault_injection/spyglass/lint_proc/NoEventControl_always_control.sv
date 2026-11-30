module top(input logic a, output logic y);
  logic t;
  always @(*) t = a;
  assign y = t;
endmodule
