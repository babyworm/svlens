module sub(input logic a, output logic y);
  logic t;
  assign y = a & t;
endmodule
module top(input logic a, output logic y); sub u(.a(a), .y(y)); endmodule
