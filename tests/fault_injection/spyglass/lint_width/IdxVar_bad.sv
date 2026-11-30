module top(input logic clk_a, input logic [2:0] idx, input logic [7:0] d, input logic we, output logic [7:0] q);
  logic [7:0] mem [0:5];
  always_ff @(posedge clk_a) if (we) mem[idx] <= d;
  assign q = mem[idx];
endmodule
