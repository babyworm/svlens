module sub(input logic clk, input logic [3:0] d, output logic [3:0] q);
  always_ff @(posedge clk)
    for (int i = 0; i < 4; i++) q[i] <= d[3-i];
endmodule
module top(input logic clk, input logic [3:0] d, output logic [3:0] q);
  sub u_sub(.clk(clk), .d(d), .q(q));
endmodule
