module top(input logic [3:0] a, input logic b, output logic q);
  assign q = (a != 4'b0) && b;
endmodule
