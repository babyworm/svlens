module t_w495(input logic a, inout wire io, output logic y);
  assign y = io & a;    // inout read but never driven inside
endmodule
