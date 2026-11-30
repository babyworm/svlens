module child #(parameter int W = 4, parameter int UNUSED_P = 7)(input logic [W-1:0] a, output logic [W-1:0] y);
  assign y = a;
endmodule
module top(input logic [3:0] a, output logic [3:0] y);
  child #(.W(4)) u(.a(a), .y(y));
endmodule
