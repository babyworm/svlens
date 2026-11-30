module leaf(input logic [7:0] a, output logic [7:0] y);
  assign y = a;
endmodule
module orphan(input logic a, output logic y);
  assign y = a;
endmodule
module top(input logic [7:0] d, output logic [7:0] q);
  leaf u0(.a(d), .y(q));
endmodule
