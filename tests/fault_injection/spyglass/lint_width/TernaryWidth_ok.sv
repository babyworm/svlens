module top(input logic s, input logic [7:0] a, input logic [3:0] b, output logic [7:0] y);
  assign y = s ? a : {4'b0, b};
endmodule
