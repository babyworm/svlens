module leaf(input logic [7:0] a, output logic [7:0] y);
  assign y = a;
endmodule
module top(input logic [3:0] d, output logic [7:0] q);
  leaf u0(.a({4'b0, d}), .y(q));
endmodule
