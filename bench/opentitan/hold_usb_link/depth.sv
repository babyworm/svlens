// Each step is one USB edge coincident with one passed system edge.
// The projected timing cone retains the receiver filter and timer.
module depth (
  input wire clk,
  input wire vbus,
  input wire [2:0] take_new,
  input wire [`FREE_BITS-1:0] free_bits,
  output wire [2:0] link_q, link_d,
  output wire [5:0] ns_q,
  output wire [11:0] timer_q,
  output wire counting,
  output reg [2:0] stage1, stage2,
  output wire mixed, coherent
);
  timing tx (.clk(clk), .vbus(vbus), .free_bits(free_bits),
             .link_q(link_q), .link_d(link_d), .ns_q(ns_q),
             .timer_q(timer_q), .counting(counting));
  // The three lanes can independently sample the old or new source
  // value. Compare stage 2 with both values at its sampling edge.
  reg [2:0] old1, old2;
  always @(posedge clk) begin
    stage1 <= (link_q & ~take_new) | (link_d & take_new);
    stage2 <= stage1;
    old1 <= link_q;
    old2 <= old1;
  end
  assign mixed = (stage2 != old2 && stage2 != old1);
  assign coherent = take_new == 3'b000 || take_new == 3'b111;
endmodule
