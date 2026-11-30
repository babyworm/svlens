module sub(input wire a, input wire b, output wire y);
  assign a = b;
  assign y = a;
endmodule
module top(input logic a, b, output logic y); sub u(.a(a), .b(b), .y(y)); endmodule
