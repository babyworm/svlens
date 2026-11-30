module top(input logic clk, input logic d, output logic q);
  logic r = 1'b0;
  always @(posedge clk) r <= d;
  assign q = r;
endmodule
