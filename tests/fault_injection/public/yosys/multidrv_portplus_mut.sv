module drv(input logic a, output logic y); assign y = a; endmodule
module top(input logic a, b, output wire y);
  drv u0(.a(a), .y(y));
  assign y = b;
endmodule
