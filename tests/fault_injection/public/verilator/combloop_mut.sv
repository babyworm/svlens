module inv(input logic a, input logic e, output logic y);
  assign y = ~(a & e);
endmodule
module top(input logic e, output logic y);
  logic n;
  inv u0(.a(n), .e(e), .y(n));
  assign y = n;
endmodule
