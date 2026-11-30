module drv(input logic a, output logic y); assign y = a; endmodule
module top(input logic a, b, output logic y);
  wire w;
  drv u0(.a(a), .y(w));
  drv u1(.a(b), .y(w));
  assign y = w;
endmodule
