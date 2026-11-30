module inv(input logic a, output logic y); assign y = ~a; endmodule
module x2(input logic a, b, output logic y); assign y = a ^ b; endmodule
module top(input logic a, output logic y);
  logic t;
  x2  u0(.a(a), .b(y), .y(t));
  inv u1(.a(t), .y(y));
endmodule
