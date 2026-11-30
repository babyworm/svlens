module top(input logic signed [7:0] a, output logic [7:0] q);
  assign q = $unsigned(a);
endmodule
