module top(input logic sel, input logic a, output logic y);
  assign y = sel ? a : 1'b0;
endmodule
