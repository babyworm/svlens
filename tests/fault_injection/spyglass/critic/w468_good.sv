module top(input logic [2:0] idx, input logic [7:0] mem, output logic y);
  assign y = mem[idx];
endmodule
