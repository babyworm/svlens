module top(input logic signed [7:0] a, input logic [7:0] b, output logic lt);
  assign lt = a < $signed(b);
endmodule
