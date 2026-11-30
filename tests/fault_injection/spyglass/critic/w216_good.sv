module top(input logic [3:0] a, output logic [1:0] y);
  logic [31:0] i;
  assign i = a;
  assign y = i[2:1];
endmodule
