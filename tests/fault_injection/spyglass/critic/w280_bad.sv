module top(input logic clk, input logic d, output logic q);
  always @(posedge clk) q <= #1 d;   // intra-assignment delay on NBA
endmodule
