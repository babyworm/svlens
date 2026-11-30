module top(input logic clk, input logic rst_n, input logic [3:0] init_val, input logic [3:0] d, output logic [3:0] q);
  always @(posedge clk or negedge rst_n)
    if (!rst_n) q <= init_val;   // async reset loads a non-constant value
    else        q <= d;
endmodule
