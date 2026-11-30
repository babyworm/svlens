module leaf #(parameter int W = 4) (input logic [W-1:0] a, output logic [W-1:0] y);
  localparam logic [3:0] MASK = 4'hF;
  assign y = a & MASK;
endmodule
module top(input logic [3:0] a, output logic [3:0] y);
  leaf #(.W(4)) u_leaf(.a(a), .y(y));
endmodule
