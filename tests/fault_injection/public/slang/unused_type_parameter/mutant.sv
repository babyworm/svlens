module leaf #(parameter type T = logic [7:0]) (input logic [7:0] a, output logic [7:0] y);
  assign y = a;
endmodule
module top(input logic [7:0] d, output logic [7:0] q);
  leaf u0(.a(d), .y(q));
endmodule
