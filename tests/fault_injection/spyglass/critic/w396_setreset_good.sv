module top(input logic clk, input logic rst_n, input logic set_n, input logic d, output logic q);
  always @(posedge clk or negedge rst_n)
    if (!rst_n)      q <= 1'b0;
    else if (!set_n) q <= 1'b1;
    else             q <= d;
endmodule
