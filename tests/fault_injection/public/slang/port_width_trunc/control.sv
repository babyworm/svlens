module leaf(input logic [3:0] a, output logic [3:0] y);
  assign y = a;
endmodule
module top(input logic [7:0] d, output logic [3:0] q);
  leaf u0(.a(d[3:0]), .y(q));
endmodule
