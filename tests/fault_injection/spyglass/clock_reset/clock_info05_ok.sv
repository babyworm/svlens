module t_clk_mux (input logic clk_a, input logic clk_b, input logic sel, input logic rst_n,
                  input logic d, output logic q);
  logic gclk;
  // glitch-free clock switch: cross-coupled enables, each synchronized on falling edge of its own clock
  logic ena1, ena2, enb1, enb2;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) ena1 <= 1'b1; else ena1 <= ~sel & ~enb2;
  always_ff @(negedge clk_a or negedge rst_n) if (!rst_n) ena2 <= 1'b1; else ena2 <= ena1;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) enb1 <= 1'b0; else enb1 <= sel & ~ena2;
  always_ff @(negedge clk_b or negedge rst_n) if (!rst_n) enb2 <= 1'b0; else enb2 <= enb1;
  assign gclk = (clk_a & ena2) | (clk_b & enb2);
  always_ff @(posedge gclk or negedge rst_n)
    if (!rst_n) q <= 1'b0; else q <= d;
endmodule
