module sub(input logic [7:0] a, output logic [3:0] y);
  assign y = a;
endmodule
module top(input logic [7:0] a, output logic [3:0] y);
  sub u(.a(a), .y(y));
endmodule
