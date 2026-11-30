module t_w123(input logic a, output logic y);
  logic u;
  assign u = ~a;
  assign y = a & u;
endmodule
