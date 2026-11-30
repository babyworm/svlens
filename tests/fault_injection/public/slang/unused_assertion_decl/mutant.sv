module top(input logic clk, input logic a, output logic q);
  property p_a; @(posedge clk) a |=> q; endproperty
  always_ff @(posedge clk) q <= a;
endmodule
