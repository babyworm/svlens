module sub(input logic [3:0] a, output logic [3:0] y);
  assign y = ~a;
endmodule
module top(input logic clk, input logic [3:0] i, output logic [3:0] o);
  logic [7:0] e;
  assign e = {i, i};
  sub u0(.a(e[3:0]), .y(o));
endmodule
