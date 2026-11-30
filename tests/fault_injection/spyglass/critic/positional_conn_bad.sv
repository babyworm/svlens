module child(input logic a, input logic b, output logic y);
  assign y = a & ~b;
endmodule
module top(input logic a, input logic b, output logic y);
  child u(b, a, y);          // positional (ordered) port connection
endmodule
