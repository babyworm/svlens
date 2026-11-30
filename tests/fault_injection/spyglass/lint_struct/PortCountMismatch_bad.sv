module sub(input logic i0, input logic i1, output logic o0, output logic o1);
  assign o0 = i0 & i1;
  assign o1 = i0 | i1;
endmodule
module t_pcm(input logic a, input logic b, output logic y);
  sub u_sub(a, b, y);         // fewer positional connections than ports
endmodule
