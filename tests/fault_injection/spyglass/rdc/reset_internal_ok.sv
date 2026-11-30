module rst_int(input logic clk, rst_n, sw, d, output logic q);
  logic soft_n;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) soft_n <= 1'b0; else soft_n <= ~sw;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q <= 1'b0; else if (!soft_n) q <= 1'b0; else q <= d;
endmodule
