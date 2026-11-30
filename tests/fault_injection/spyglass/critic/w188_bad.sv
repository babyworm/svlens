module top(input wire clk, input wire din, input wire force_lo, output logic q);
  assign din = force_lo ? 1'b0 : 1'bz;   // continuous drive onto an input port net
  always @(posedge clk) q <= din;
endmodule
