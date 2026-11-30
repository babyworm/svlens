module top(input logic clk, input logic [3:0] i, output logic [3:0] o);
  logic tmp;
  assign tmpp = i[0] & i[1];
  assign o = {3'b0, tmp};
endmodule
