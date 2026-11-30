module leaf(input logic [3:0] a, output logic [3:0] y);
  logic [3:-1] t;
  assign t = {a, 1'b0};
  assign y = t[3:0];
endmodule
module top(input logic [3:0] a, output logic [3:0] y);
  leaf u_leaf(.a(a), .y(y));
endmodule
