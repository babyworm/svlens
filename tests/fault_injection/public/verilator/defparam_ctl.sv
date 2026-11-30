module sub #(parameter int W = 4) (input logic [W-1:0] a, output logic [W-1:0] y);
  assign y = a;
endmodule
module top(input logic [7:0] a, output logic [7:0] y);
  sub #(.W(8)) u(.a(a), .y(y));
endmodule
