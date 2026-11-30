module top(input logic [7:0] d, output logic [7:0] q);
  logic [7:0] k;
  assign q = d ^ k;
endmodule
