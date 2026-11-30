module sub(input logic clk, input logic clr, input logic d, output logic q);
  always_ff @(posedge clk or posedge clr) begin
    if (clr) q <= 1'b0;
    else q <= d;
  end
endmodule
module top(input logic clk, input logic clr, input logic d, output logic q);
  sub u_sub(.clk(clk), .clr(clr), .d(d), .q(q));
endmodule
