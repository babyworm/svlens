module drv(input logic v, output logic o);
  assign o = v;
endmodule
module top(input logic a, input logic b, output wire y);
  drv u0(.v(a), .o(y));
  drv u1(.v(b), .o(y));
endmodule
