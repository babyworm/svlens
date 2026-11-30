module top(input logic [7:0] a, input logic [3:0] b, output logic [8:0] y);
  assign y = {1'b0, a} + {5'b0, b};
endmodule
