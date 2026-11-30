module top(input logic [3:0] a, output logic y);
  assign y = (a >= 4'd1);
endmodule
