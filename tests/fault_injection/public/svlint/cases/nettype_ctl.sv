`default_nettype none
module sub(input logic a, output logic y);
  assign y = ~a;
endmodule
module top(input logic a, output logic y);
  logic mid;
  sub u_a(.a(a), .y(mid));
  sub u_b(.a(mid), .y(y));
endmodule
`default_nettype wire
