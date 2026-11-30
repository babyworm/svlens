module helper(input logic a, output logic y);
  assign y = ~a;
endmodule
module t_top(input logic a, output logic y);
  assign y = a;         // helper is never instantiated -> second top-level unit
endmodule
