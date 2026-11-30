module top(input logic clk, rst, d, rv, output logic q);
  always @(posedge clk or posedge rst)
    if (rst) q <= 1'b0; else q <= d ^ rv;
endmodule
