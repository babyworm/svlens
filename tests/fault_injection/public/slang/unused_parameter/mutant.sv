module leaf #(parameter int W = 8) (input logic [7:0] a, output logic [7:0] y);
  assign y = a;
endmodule
module top(input logic [7:0] d, output logic [7:0] q);
  leaf #(.W(8)) u0(.a(d), .y(q));
endmodule
