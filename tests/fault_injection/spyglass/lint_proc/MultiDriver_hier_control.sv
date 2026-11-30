module drv(input logic v, output logic o);
  assign o = v;
endmodule
module top(input logic a, input logic b, output wire y0, output wire y1);
  drv u0(.v(a), .o(y0));
  drv u1(.v(b), .o(y1));
endmodule
