module top(input wire clk, input wire din, input wire force_lo, output logic q);
  wire din_i;
  assign din_i = force_lo ? 1'b0 : din;
  always @(posedge clk) q <= din_i;
endmodule
