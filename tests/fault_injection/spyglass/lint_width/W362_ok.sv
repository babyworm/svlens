module top(input logic [7:0] a, input logic [3:0] b, output logic eq);
  assign eq = (a == {4'b0, b});
endmodule
