module sub(input logic [7:0] a, output logic [3:0] y);
  assign y = a[3:0];
  logic unused; assign unused = ^a[7:4];
endmodule
module top(input logic [7:0] a, output logic [3:0] y);
  sub u(.a(a), .y(y));
endmodule
