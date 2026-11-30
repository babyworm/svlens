module leaf(input logic clk, input logic en, input logic d, output logic q);
  always_ff @(posedge clk) begin
    if (en);
    q <= d;
  end
endmodule
module top(input logic clk, input logic en, input logic d, output logic q);
  leaf u_leaf(.clk(clk), .en(en), .d(d), .q(q));
endmodule
