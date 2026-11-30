module t_data_clk (input logic clk_a, input logic strobe, input logic rst_n,
                   input logic [3:0] d, output logic [3:0] q, output logic seen);
  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) seen <= 1'b0; else seen <= strobe;
  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) q <= '0; else if (strobe) q <= d;
endmodule
