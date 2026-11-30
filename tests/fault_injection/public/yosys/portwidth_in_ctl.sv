module sub(input logic [7:0] a, output logic [7:0] y); assign y = a + 8'd1; endmodule
module top(input logic [15:0] a, output logic [7:0] y);
  sub u(.a(a[7:0]), .y(y));
endmodule
