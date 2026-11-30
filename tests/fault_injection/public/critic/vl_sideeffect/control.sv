module top(input logic clk, output logic [7:0] y);
  logic [7:0] mem [4];
  int idx;
  always_ff @(posedge clk) begin idx <= (idx + 1) % 4; mem[idx] <= mem[idx] + 8'd1; end
  assign y = mem[0];
endmodule
