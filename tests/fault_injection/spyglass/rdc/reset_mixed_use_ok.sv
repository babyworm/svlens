module rst_mixed(input logic clk, rst_n, d0, d1, output logic q0, q1);
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q0 <= 1'b0; else q0 <= d0;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q1 <= 1'b0; else q1 <= d1;
endmodule
