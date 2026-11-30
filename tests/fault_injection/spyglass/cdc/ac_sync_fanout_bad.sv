module top(input logic clk_a, clk_b, rst_n, din, output logic dout, output logic tap);
  logic a, m;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a <= 1'b0; else a <= din;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) m <= 1'b0; else m <= a;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) dout <= 1'b0; else dout <= m;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) tap <= 1'b0; else tap <= ~m; // metastable 1st stage fans out
endmodule
