module leaf(input logic [7:0] a, output logic [7:0] y, output logic v);
  assign y = a;
  assign v = 1'b1;
endmodule
module top(input logic [7:0] d, output logic [7:0] q, output logic vo);
  leaf u0(.a(d), .y(q), .v(vo));
endmodule
