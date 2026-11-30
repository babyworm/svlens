module t_w257(input logic a, output logic y);
  assign #2 y = a;      // delay ignored by synthesis
endmodule
