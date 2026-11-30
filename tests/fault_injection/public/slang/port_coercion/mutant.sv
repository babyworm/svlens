module leaf(input wire a, output logic y);
  assign a = 1'b0;
  assign y = a;
endmodule
module top(input logic d, output logic q);
  leaf u0(.a(d), .y(q));
endmodule
