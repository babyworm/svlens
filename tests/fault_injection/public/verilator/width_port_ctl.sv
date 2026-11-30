module sub(input logic [7:0] a, output logic [7:0] y);
  assign y = a;
endmodule
module top(input logic [3:0] a, output logic [7:0] y);
  sub u(.a({4'b0, a}), .y(y));
endmodule
