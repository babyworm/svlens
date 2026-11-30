module top(input logic [7:0] a, input logic [2:0] s, output logic [3:0] y);
  assign y = a[s*2 +: 4];
endmodule
