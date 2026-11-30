module top(input logic [3:0] a, output logic q);
  assign q = (a & 4'h1) == 4'h1;
endmodule
