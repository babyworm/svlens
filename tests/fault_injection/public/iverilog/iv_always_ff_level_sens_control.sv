module top(input logic clk, input logic rst_n, input logic [3:0] i, output logic [3:0] o);
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) o <= '0; else o <= i;
endmodule
