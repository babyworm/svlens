module top(input logic [1:0] clk, input logic d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
