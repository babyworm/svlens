`define WIDTH_SEL 1
`define WIDTH_SEL 2
module top(input logic clk, input logic [3:0] i, output logic [3:0] o);
  assign o = i >> `WIDTH_SEL;
endmodule
