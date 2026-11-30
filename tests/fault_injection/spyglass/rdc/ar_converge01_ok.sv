module rdc_conv(input logic clk, rst_a_n, rst_b_n, d0, d1, output logic q_b);
  logic a0, a1, ax;
  always_ff @(posedge clk or negedge rst_a_n) if (!rst_a_n) begin a0 <= 1'b0; a1 <= 1'b0; ax <= 1'b0; end else begin a0 <= d0; a1 <= d1; ax <= a0 ^ a1; end
  always_ff @(posedge clk or negedge rst_b_n) if (!rst_b_n) q_b <= 1'b0; else q_b <= ax;
endmodule
