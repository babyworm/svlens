module top(input logic [7:0] a, input logic s, output logic [3:0] y);
  assign y = a[s*4 +: 4];
endmodule
