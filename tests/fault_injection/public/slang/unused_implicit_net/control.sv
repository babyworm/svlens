module leaf(input logic a, output logic y);
  assign y = a;
endmodule
module top(input logic d, output logic q);
  wire n_out;
  leaf u0(.a(d), .y(n_out));
  assign q = n_out;
endmodule
