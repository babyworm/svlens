module sub(input logic a, input logic b, output logic y);
  assign y = a & b;
endmodule
module top(input logic a, output logic o);
  sub u(.a(a), .b(), .y(o));
endmodule
