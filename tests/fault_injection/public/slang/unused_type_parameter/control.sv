module leaf #(parameter type T = logic [7:0]) (input T a, output T y);
  assign y = a;
endmodule
module top(input logic [7:0] d, output logic [7:0] q);
  leaf u0(.a(d), .y(q));
endmodule
