module sub(input logic clk, input logic [3:0] d, output logic [3:0] q);
  always_ff @(posedge clk) q <= {d[0], d[1], d[2], d[3]};
endmodule
module top(input logic clk, input logic [3:0] d, output logic [3:0] q);
  sub u_sub(.clk(clk), .d(d), .q(q));
endmodule
