module rx(input logic clk, input wire [7:0] word, spare, input wire pad, output logic y);
  always_ff @(posedge clk) y<=word[0];
endmodule
module top(input wire clk, rst_n, input wire [7:0] payload, debug, enable, input wire aux, output wire y);
  rx u_rx(clk, payload, enable, aux, y);
endmodule
