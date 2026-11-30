module top(input logic a, b, output logic y);
  wire r;
  assign r = a & b;
  assign y = r;
endmodule
