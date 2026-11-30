module top(input logic clk, input logic a, input logic b, output logic [1:0] q);
  always @(posedge clk) q[0] <= a;   // bits of one bus driven from
  always @(posedge clk) q[1] <= b;   // different sequential blocks
endmodule
