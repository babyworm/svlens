module leaf(input logic i, output logic o);
  assign o = ~i;
endmodule
module t_combh(input logic a, output logic y);
  logic n0, n1;
  leaf u0(.i(a), .o(n0));
  assign n1 = n0 ^ a;
  assign y = n1;
endmodule
