module top(input logic d, output logic q);
  logic r;
  assign q = d;
  final r <= d;
endmodule
