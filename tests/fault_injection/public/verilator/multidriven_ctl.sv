module top(input logic clk, input logic a, input logic b, output logic q);
  logic unused; assign unused = b;
  always_ff @(posedge clk) q <= a;
endmodule
