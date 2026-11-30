module sub(input wire [3:0] a, output wire [3:0] y);
  assign y = ~a;
endmodule
module top(input logic clk, input logic [3:0] i, output logic [3:0] o);
  wire [3:0] w;
  sub u0(.a(i), .y(w));
  assign o = w;
endmodule
