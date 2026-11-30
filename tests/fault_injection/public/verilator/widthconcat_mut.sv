module top(input logic [3:0] a, output logic [35:0] y);
  assign y = {a, 1};
endmodule
