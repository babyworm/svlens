module sub(input logic a, input logic b, output logic y);
  assign y = a & b;
endmodule
module top(input logic a, input logic b, output logic y);
  logic unused; assign unused = b;
  sub u(.a(a), .y(y));
endmodule
