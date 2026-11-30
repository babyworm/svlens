package p; localparam int K = 3; endpackage
module top(input logic [7:0] d, output logic [7:0] q);
  import p::*;
  assign q = d + 8'(K);
endmodule
