module top(input real r, input logic b, output logic q);
  assign q = (r != 0.0) && b;
endmodule
