module top(input logic [7:0] d, output logic [3:0] q);
  assign q = d[3:0];
endmodule
