module sub(input logic i0, input logic i1, output logic o0, output logic o1);
  assign o0 = i0 & i1;
  assign o1 = i0 | i1;
endmodule
module t_w287a(input logic a, input logic b, output logic y, output logic z);
  sub u_sub(.i0(a), .i1(), .o0(y), .o1(z));   // input i1 left unconnected
endmodule
