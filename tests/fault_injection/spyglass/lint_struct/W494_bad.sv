module t_w494(input logic a, inout wire io, output logic y);
  assign y = a;         // inout io neither read nor driven
endmodule
