module top(input logic [3:0] d, output logic [35:0] q);
  assign q = {d, 1};
endmodule
