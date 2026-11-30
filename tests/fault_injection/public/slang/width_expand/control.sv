module top(input logic [3:0] d, output logic [7:0] q);
  assign q = {4'b0, d};
endmodule
