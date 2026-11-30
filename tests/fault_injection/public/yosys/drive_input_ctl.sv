module sub(input wire a, input wire b, output wire y);
  assign y = a & b;
endmodule
module top(input logic a, b, output logic y); sub u(.a(a), .b(b), .y(y)); endmodule
