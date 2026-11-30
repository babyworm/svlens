module helper(input logic a, output logic y);
  assign y = ~a;
endmodule
module t_top(input logic a, output logic y);
  helper u_h(.a(a), .y(y));
endmodule
