module leaf(input logic i, output logic o);
  assign o = ~i;
endmodule
module t_uop(input logic a, output logic y, output logic z);
  leaf u_leaf(.i(a), .o(y));
  // z is a top output port with no driver anywhere in the hierarchy
endmodule
