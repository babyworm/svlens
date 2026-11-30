module top(input logic [3:0] a, input logic s, output logic [3:0] q);
  assign q = a + (s ? 4'h1 : 4'h0);
endmodule
