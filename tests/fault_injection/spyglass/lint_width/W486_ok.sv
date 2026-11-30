module top(input logic [7:0] a, output logic [9:0] y);
  assign y = {2'b0, a} << 2;
endmodule
