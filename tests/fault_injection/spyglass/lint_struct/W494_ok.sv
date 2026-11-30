module t_w494(input logic a, input logic en, inout wire io, output logic y);
  assign io = en ? a : 1'bz;
  assign y  = io;
endmodule
