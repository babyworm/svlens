module drv(input logic a, output logic y); assign y = a; endmodule
module top(input logic a, b, output logic y);
  logic w0, w1;
  drv u0(.a(a), .y(w0));
  drv u1(.a(b), .y(w1));
  assign y = w0 ^ w1;
endmodule
