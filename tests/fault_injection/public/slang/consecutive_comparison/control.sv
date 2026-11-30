module top(input logic [3:0] a, input logic [3:0] b, input logic [3:0] c, output logic q);
  assign q = (a < b) && (b < c);
endmodule
