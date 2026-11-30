module t_w495(input logic a, input logic en, inout wire io, output logic y);
  assign io = en ? a : 1'bz;
  assign y  = io & a;
endmodule
