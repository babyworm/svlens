module leaf(input logic [3:0] a, output logic y);
  assign y = (a == 4'b0101);
endmodule
module top(input logic [3:0] a, output logic y);
  leaf u_leaf(.a(a), .y(y));
endmodule
