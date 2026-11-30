module leaf(input logic i, output logic o);
  assign o = ~i;
endmodule
module t_uit(input logic a, output logic y);
  logic n;              // declared, never driven
  leaf u_leaf(.i(n), .o(y));   // instance input terminal fed by undriven net
endmodule
