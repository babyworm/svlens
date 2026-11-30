module top(input logic clk, input logic [3:0] i, output logic [3:0] o);
  logic [3:0] mem [0:3];
  always_ff @(posedge clk) mem[i[1:0]] <= i;
  always @* o = mem[i[3:2]];
endmodule
