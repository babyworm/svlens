localparam int W = 4;
module sub(input logic [W-1:0] a, output logic [W-1:0] y);
  assign y = ~a;
endmodule
module top(input logic [W-1:0] a, output logic [W-1:0] y);
  sub u_sub(.a(a), .y(y));
endmodule
