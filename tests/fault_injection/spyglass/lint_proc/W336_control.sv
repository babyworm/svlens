module top(input logic clk, input logic d, output logic q);
  logic t;
  always @(posedge clk) begin
    t <= d;
    q <= t;
  end
endmodule
