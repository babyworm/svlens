module top(input logic [1:0] idx, input logic [7:0] mem, output logic y);
  assign y = mem[idx];   // 2-bit index cannot address 8 elements
endmodule
