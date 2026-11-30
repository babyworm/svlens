module child(input logic clk, input logic rst_n, input logic d, output logic q);
  always @(posedge clk or negedge rst_n)
    if (!rst_n) q <= 1'b0;
    else        q <= d;
endmodule
module top(input logic clk, input logic rst_n, input logic d, output logic q);
  child u(.clk(clk), .rst_n(1'b1), .d(d), .q(q));   // async reset tied constant
endmodule
