module sub(input logic a, b, output logic y);
  wire t;
  assign t = a & b;
  assign y = t;
endmodule
module top(input logic a, b, output logic y); sub u(.a(a), .b(b), .y(y)); endmodule
