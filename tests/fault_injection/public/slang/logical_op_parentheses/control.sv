module top(input logic a, input logic b, input logic c, output logic q);
  assign q = (a && b) || c;
endmodule
