module top(input logic [1:0] a, input logic [1:0] b, output logic y);
  always @(*) y = (a === b);
endmodule
