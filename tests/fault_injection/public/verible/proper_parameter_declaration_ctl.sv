module leaf(input logic [7:0] a, output logic [7:0] y);
  localparam int SHIFT = 2;
  assign y = a << SHIFT;
endmodule
module top(input logic [7:0] a, output logic [7:0] y);
  leaf u_leaf(.a(a), .y(y));
endmodule
