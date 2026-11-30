module sub(input logic [3:0] a, output logic [3:0] y);
  assign y = ~a;
endmodule
module top(input logic clk, input logic [3:0] i, output logic [3:0] o);
  wire [3:0] w;
  sub u0(.a(i), .y(w));
  sub u1(.a(w), .y(o));
endmodule
