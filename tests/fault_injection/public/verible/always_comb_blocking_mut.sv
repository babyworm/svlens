module leaf(input logic a, b, output logic y);
  always_comb y <= a ^ b;
endmodule
module top(input logic a, b, output logic y);
  leaf u_leaf(.a(a), .b(b), .y(y));
endmodule
