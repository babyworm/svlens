module leaf(input logic a, output logic y, inout wire z);
  assign y = a ^ z;
  assign z = a;
endmodule
module top(input logic d, output logic q, inout wire zz);
  leaf u0(.a(d), .y(q), .z(zz));
endmodule
