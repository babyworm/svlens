package p; localparam int K = 3; localparam int J = 4; endpackage
module top(input logic [7:0] d, output logic [7:0] q);
  import p::J;
  assign q = d + 8'(J);
endmodule
