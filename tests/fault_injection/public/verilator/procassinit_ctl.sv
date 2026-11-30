module top(input logic clk, input logic rst, input logic d, output logic q);
  logic r;
  always @(posedge clk) if (rst) r <= 1'b0; else r <= d;
  assign q = r;
endmodule
