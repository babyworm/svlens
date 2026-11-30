module child(input logic clk, input logic a, output logic y);
  always_ff @(posedge clk) y <= a;
endmodule
module top(input logic clk, input logic din, output logic y);
  logic data_q;
  always_ff @(posedge clk) data_q <= din;
  child u(.clk(clk), .a(data_qq), .y(y));
endmodule
