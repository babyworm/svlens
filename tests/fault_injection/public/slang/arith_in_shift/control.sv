module top(input logic [7:0] a, input logic [2:0] s, output logic [7:0] q);
  assign q = a << (s + 3'd1);
endmodule
