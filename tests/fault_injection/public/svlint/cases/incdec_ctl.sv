module sub(input logic clk, output logic [3:0] cnt);
  logic [3:0] c;
  always_ff @(posedge clk) c <= c + 4'd1;
  assign cnt = c;
endmodule
module top(input logic clk, output logic [3:0] cnt);
  sub u_sub(.clk(clk), .cnt(cnt));
endmodule
