module sub(input logic [3:0] a, output logic [3:0] y);
  localparam bit [3:0] MASK = 4'hA;
  assign y = a & MASK;
endmodule
module top(input logic [3:0] a, output logic [3:0] y);
  sub u_sub(.a(a), .y(y));
endmodule
