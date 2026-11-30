module drv(input logic a, output logic y); assign y = ~a; endmodule
module top(input wire a, input wire b, output wire y);
  drv u0(.a(a), .y(b));
  assign y = b;
endmodule
