module sub(input logic clk, output logic [3:0] q);
  localparam logic [3:0] INIT = 4'b10x1;
  always_ff @(posedge clk) q <= INIT;
endmodule
module top(input logic clk, output logic [3:0] q);
  sub u_sub(.clk(clk), .q(q));
endmodule
