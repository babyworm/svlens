module top(input logic [3:0] a, input logic [3:0] b, output logic q);
  assign q = !(a == b);
endmodule
