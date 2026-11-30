module drv(input logic a, output logic y); assign y = ~a; endmodule
module top(input wire a, input wire b, output wire y);
  wire t;
  drv u0(.a(a), .y(t));
  assign y = t & b;
endmodule
