module sink(input wire [7:0] d, output wire y);
 assign y = ^d;
endmodule
module top(input logic clk, input wire [7:0] d, output logic [9:0] q);
 wire [7:0] direct_hole, plain, empty, low_hole, direct_source, lower, flipped;
 wire [3:0] missing;
 assign direct_hole[5:0]=d[5:0];
 assign low_hole[7:4]=d[7:4];
 assign plain[5:0]=d[5:0];
 wire [7:0] replay=plain;
 assign direct_source[3:0]=d[3:0];
 assign lower=direct_source;
 assign flipped={direct_source[3:0],direct_source[7:4]};
 wire [9:0] t;
 sink a(direct_hole,t[0]), b({missing,d[3:0]},t[1]), c(empty,t[2]), e(replay,t[3]), f(lower,t[4]),
      g(flipped,t[5]), h(low_hole,t[6]), j(d,t[7]), k({4'b0,d[3:0]},t[8]), l(,t[9]);
 always_ff @(posedge clk) q<=t;
endmodule
