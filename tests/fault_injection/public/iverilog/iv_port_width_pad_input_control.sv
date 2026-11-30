module sub(input logic [7:0] a, output logic [7:0] y);
  assign y = ~a;
endmodule
module top(input logic clk, input logic [3:0] i, output logic [3:0] o);
  logic [7:0] y;
  sub u0(.a({4'h0, i}), .y(y));
  assign o = y[3:0];
endmodule
