module top(input logic [7:0] a, input logic [7:0] b, output logic [7:0] y);
  logic [3:0] s;
  assign s = a[3:0] + b[3:0];
  assign y = {4'b0, s};
  logic unused; assign unused = ^{a[7:4], b[7:4]};
endmodule
