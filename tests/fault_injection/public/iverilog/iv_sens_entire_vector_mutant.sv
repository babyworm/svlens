module top(input logic clk, input logic [3:0] i, output logic [3:0] o);
  logic [7:0] v;
  assign v = {i, i};
  always @* o = v[3:0];
endmodule
