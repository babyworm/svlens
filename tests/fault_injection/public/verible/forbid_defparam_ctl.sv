module leaf #(parameter int W = 4) (input logic [7:0] a, output logic [7:0] y);
  assign y = a << W;
endmodule
module top(input logic [7:0] a, output logic [7:0] y);
  leaf #(.W(2)) u_leaf(.a(a), .y(y));
endmodule
