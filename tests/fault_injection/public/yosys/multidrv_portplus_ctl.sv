module drv(input logic a, output logic y); assign y = a; endmodule
module top(input logic a, b, output wire y);
  wire t;
  drv u0(.a(a), .y(t));
  assign y = t | b;
endmodule
