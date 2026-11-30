module rdc_nr(input logic clk, rst_a_n, d, output logic q_b);
  logic q_a;
  always_ff @(posedge clk or negedge rst_a_n) if (!rst_a_n) q_a <= 1'b0; else q_a <= d;
  always_ff @(posedge clk) if (rst_a_n) q_b <= q_a;
endmodule
