module top(input logic clk, rst, d, output logic q);
  always @(posedge clk or posedge rst)
    q <= d;
endmodule
