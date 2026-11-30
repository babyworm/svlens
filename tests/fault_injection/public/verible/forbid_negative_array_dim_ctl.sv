module leaf(input logic [3:0] a, output logic [3:0] y);
  logic [4:0] t;
  assign t = {a, 1'b0};
  assign y = t[4:1];
endmodule
module top(input logic [3:0] a, output logic [3:0] y);
  leaf u_leaf(.a(a), .y(y));
endmodule
