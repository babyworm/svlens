module top(input logic clk, input logic a, output logic q);
  property p_a; @(posedge clk) a |=> q; endproperty
  assert property (p_a);
  always_ff @(posedge clk) q <= a;
endmodule
