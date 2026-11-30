module top(input logic signed [7:0] a, output logic f);
  assign f = (a > -8'sd1);
endmodule
