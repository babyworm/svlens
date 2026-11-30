module sub(input logic a, output logic y, output logic z);
  assign y = a;
  assign z = ~a;
endmodule
module top(input logic a, output logic y, output logic z);
  sub u(a, y, z);
endmodule
