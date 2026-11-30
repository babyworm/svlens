module drv(input logic clk, input logic d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
module top(input logic clk, input logic a, input logic b, output logic q);
  logic n;
  always_ff @(posedge clk) n <= a ^ b;
  drv u(.clk(clk), .d(n), .q(q));
endmodule
