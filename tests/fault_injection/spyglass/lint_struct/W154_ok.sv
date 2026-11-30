module leaf(input logic i, output logic o);
  assign o = ~i;
endmodule
module t_w154(input logic a, output logic y);
  wire imp_n;
  leaf u0(.i(a), .o(imp_n));
  leaf u1(.i(imp_n), .o(y));
endmodule
