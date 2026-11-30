module top(input logic [7:0] a, input logic [7:0] b, output logic [7:0] y);
  logic [3:0] s;
  assign s = a + b;
  assign y = {4'b0, s};
endmodule
