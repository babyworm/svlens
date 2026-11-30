module sub(input logic [3:0] a, input logic [3:0] b, output logic [3:0] y);
  assign y = a ^ b;
endmodule
module top(input logic clk, input logic [3:0] i, output logic [3:0] o);
  sub u0(.a(i), .b(i), .y(o));
endmodule
