module top(input logic clk, output logic [7:0] y);
  logic [7:0] mem [4];
  int idx;
  function automatic int nxt(); idx++; return idx % 4; endfunction
  always_ff @(posedge clk) mem[nxt()] += 8'd1;
  assign y = mem[0];
endmodule
