module sub(input logic clk, input logic clr, input logic d, output logic q);
  always @(clr) begin
    if (clr) assign q = 1'b0;
    else deassign q;
  end
  always @(posedge clk) q <= d;
endmodule
module top(input logic clk, input logic clr, input logic d, output logic q);
  sub u_sub(.clk(clk), .clr(clr), .d(d), .q(q));
endmodule
