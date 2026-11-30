module t_clk_mux (input logic clk_a, input logic clk_b, input logic sel, input logic rst_n,
                  input logic d, output logic q);
  logic gclk;
  assign gclk = sel ? clk_b : clk_a;
  always_ff @(posedge gclk or negedge rst_n)
    if (!rst_n) q <= 1'b0; else q <= d;
endmodule
