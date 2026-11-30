module leaf(input logic i, output logic o);
  assign o = ~i;
endmodule
module t_uot(input logic a, output logic y);
  wire nc;
  leaf u0(.i(a), .o(nc));      // instance output drives a net that goes nowhere
  leaf u1(.i(a), .o(y));
endmodule
