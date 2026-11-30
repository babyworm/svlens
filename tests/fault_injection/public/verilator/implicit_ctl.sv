module sub(input logic a, output logic y);
  assign y = ~a;
endmodule
module top(input logic a, output logic y);
  logic mid;
  sub u0(.a(a), .y(mid));
  sub u1(.a(mid), .y(y));
endmodule
