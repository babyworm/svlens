module top(input logic clk, input logic [3:0] i, output logic [3:0] o);
  logic [7:0] k;
  assign k = 8'hFF;
  assign o = k[3:0] ^ i;
endmodule
