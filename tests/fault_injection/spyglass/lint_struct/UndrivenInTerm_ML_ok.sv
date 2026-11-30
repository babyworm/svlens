module leaf(input logic i, output logic o);
  assign o = ~i;
endmodule
module t_uit(input logic a, output logic y);
  logic n;
  assign n = a;
  leaf u_leaf(.i(n), .o(y));
endmodule
