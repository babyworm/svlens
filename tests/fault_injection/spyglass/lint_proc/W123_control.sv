module top(input logic clk, input logic d, output logic q);
  logic set_v;
  assign set_v = d;
  always_ff @(posedge clk) q <= set_v;
endmodule
