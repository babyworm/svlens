module sub(input logic clk, input logic d, output logic q);
  logic t;
  always_ff @(posedge clk) begin
    t <= d;
    q <= t;
  end
endmodule
module top(input logic clk, input logic d, output logic q);
  sub u_sub(.clk(clk), .d(d), .q(q));
endmodule
