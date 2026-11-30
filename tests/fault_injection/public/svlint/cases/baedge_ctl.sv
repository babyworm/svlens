module sub(input logic clk, input logic d, output logic q);
  always @(posedge clk) q <= d;
endmodule
module top(input logic clk, input logic d, output logic q);
  sub u_sub(.clk(clk), .d(d), .q(q));
endmodule
