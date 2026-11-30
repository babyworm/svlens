module top(input logic [7:0] a, output logic y);
  logic [3:0] k;
  assign k = 4'd7;
  assign y = a[k];
endmodule
