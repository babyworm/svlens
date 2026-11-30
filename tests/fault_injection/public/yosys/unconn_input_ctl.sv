module sub(input logic a, input logic b, output logic y);
  assign y = a & b;
endmodule
module top(input logic a, b, output logic o);
  sub u(.a(a), .b(b), .y(o));
endmodule
