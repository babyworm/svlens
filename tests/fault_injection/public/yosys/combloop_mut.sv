module sub(input logic a, output logic y);
  logic t;
  assign t = a ^ y;
  assign y = ~t;
endmodule
module top(input logic a, output logic y); sub u(.a(a), .y(y)); endmodule
