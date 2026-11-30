module sub(input logic [1:0] a, output logic [3:0] y);
  logic [3:0] t;
  assign t[1:0] = a;
  assign t[3:2] = ~a;
  assign y = t;
endmodule
module top(input logic [1:0] a, output logic [3:0] y); sub u(.a(a), .y(y)); endmodule
