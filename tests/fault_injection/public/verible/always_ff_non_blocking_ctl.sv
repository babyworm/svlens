module pipe(input logic clk, input logic d, output logic q);
  logic s1;
  always_ff @(posedge clk) begin
    s1 <= d;
    q <= s1;
  end
endmodule
module top(input logic clk, input logic d, output logic q);
  pipe u_pipe(.clk(clk), .d(d), .q(q));
endmodule
