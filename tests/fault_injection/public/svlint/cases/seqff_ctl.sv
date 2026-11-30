module sub(input logic clk, input logic a, input logic b, output logic y, output logic z);
  always_ff @(posedge clk) y <= a;
  always_ff @(posedge clk) z <= b;
endmodule
module top(input logic clk, input logic a, input logic b, output logic y, output logic z);
  sub u_sub(.clk(clk), .a(a), .b(b), .y(y), .z(z));
endmodule
