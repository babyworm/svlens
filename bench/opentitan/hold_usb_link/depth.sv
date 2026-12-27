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

// System edges fall strictly between USB edges. Group each system
// sample with the following USB step, using the pre-USB source value.
module offset (
  input wire clk, vbus,
  input wire [`FREE_BITS-1:0] free_bits,
  output wire [2:0] link_q,
  output wire [5:0] ns_q,
  output wire [11:0] timer_q,
  output wire counting, late_capture, changed_capture,
  output reg [2:0] stage1, stage2,
  output reg sys_before_usb = 1
);
  wire [2:0] link_d;
  timing tx (.clk(clk), .vbus(vbus), .free_bits(free_bits),
             .link_q(link_q), .link_d(link_d), .ns_q(ns_q),
             .timer_q(timer_q), .counting(counting));
  reg sampled = 0, dirty = 0;
  always @(posedge clk) begin
    sys_before_usb <= !sys_before_usb;
    dirty <= (!sys_before_usb && dirty) || link_q != link_d;
    if (sys_before_usb) begin
      sampled <= 1;
      stage1 <= link_q;
      stage2 <= stage1;
    end
  end
  assign late_capture = sys_before_usb && sampled && dirty;
  assign changed_capture = sys_before_usb && sampled && stage1 != link_q;
endmodule
