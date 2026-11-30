module leaf(input logic i, output logic o);
  assign o = ~i;
endmodule
module t_uot(input logic a, output logic y);
  wire nc;
  leaf u0(.i(a), .o(nc));
  leaf u1(.i(nc), .o(y));
endmodule
