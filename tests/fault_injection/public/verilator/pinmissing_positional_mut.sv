module sub(input logic a, output logic y, output logic z);
  assign y = a;
  assign z = ~a;
endmodule
module top(input logic a, output logic y, output logic z);
  logic unused; assign unused = 1'b0;
  assign z = unused;
  sub u(a, y);
endmodule
