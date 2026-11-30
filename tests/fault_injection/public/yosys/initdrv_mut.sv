module top(input logic a, b, output logic y);
  (* init = 1'b1 *) wire r;
  assign r = a & b;
  assign y = r;
endmodule
