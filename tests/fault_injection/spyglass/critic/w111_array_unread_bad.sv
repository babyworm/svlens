module top(input logic clk, input logic [3:0] d, input logic [1:0] wa, input logic [1:0] ra, output logic [3:0] y);
  logic [3:0] mem [0:3];
  always @(posedge clk) mem[wa] <= d;
  assign y = mem[0] ^ mem[1] ^ mem[2];   // mem[3] written but never read
endmodule
