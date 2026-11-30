module sub(input logic i0, input logic i1, output logic o0, output logic o1);
  assign o0 = i0 & i1;
  assign o1 = i0 | i1;
endmodule
module t_w287b(input logic a, input logic b, output logic y);
  sub u_sub(.i0(a), .i1(b), .o0(y), .o1());   // output o1 left unconnected
endmodule
