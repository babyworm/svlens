module sub(input logic [3:0] a, output logic [3:0] y);
  assign y = ~a;
endmodule
module top(input logic clk, input logic [3:0] i, output logic [3:0] o);
  logic [3:0] nn;
  sub u0(.a(i), .y(nn));
  assign o = nn;
endmodule
