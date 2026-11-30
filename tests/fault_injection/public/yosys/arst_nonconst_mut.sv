module top(input logic clk, rst, d, rv, output logic q);
  always @(posedge clk or posedge rst)
    if (rst) q <= rv; else q <= d;
endmodule
