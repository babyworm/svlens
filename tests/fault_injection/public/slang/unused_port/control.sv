module leaf(input logic a, input logic b, output logic y);
  assign y = a & b;
endmodule
module top(input logic d, input logic e, output logic q);
  leaf u0(.a(d), .b(e), .y(q));
endmodule
