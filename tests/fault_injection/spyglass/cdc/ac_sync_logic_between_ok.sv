module top(input logic clk_a, clk_b, rst_n, din, en_b, output logic dout);
  logic a, m, m2, s;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a <= 1'b0; else a <= din;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) m <= 1'b0; else m <= a;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) s <= 1'b0; else s <= m;
  assign m2 = s & en_b;   // logic moved after the second sync flop
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) dout <= 1'b0; else dout <= m2;
endmodule
