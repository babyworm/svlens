module sub #(parameter int W = 4, parameter int D = 2) (input logic [7:0] a, output logic [7:0] y);
  assign y = a >> (W - D);
endmodule
module top(input logic [7:0] a, output logic [7:0] y);
  sub #(.W(2), .D(4)) u_sub(.a(a), .y(y));
endmodule
