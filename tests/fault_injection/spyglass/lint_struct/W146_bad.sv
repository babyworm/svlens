module sub(input logic i0, input logic i1, output logic o0, output logic o1);
  assign o0 = i0 & i1;
  assign o1 = i0 | i1;
endmodule
module t_w146(input logic a, input logic b, output logic y, output logic z);
  sub u_sub(a, b, y, z);      // positional port association
endmodule
