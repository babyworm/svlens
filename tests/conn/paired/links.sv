module source_leaf #(parameter int W=8)(
  input logic clk_a, rst_n, input logic [W-1:0] value, output logic [W-1:0] data, output logic flag);
  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) begin data <= '0; flag <= '0; end else begin data <= value; flag <= ^value; end
endmodule
module sink_leaf #(parameter int W=8)(
  input logic clk_b, rst_n, input logic [W-1:0] data, input logic valid, output logic [W-1:0] y);
  always_ff @(posedge clk_b or negedge rst_n)
    if (!rst_n) y <= '0; else if(valid) y <= data;
endmodule
module top(input logic clk_a,clk_b,rst_n,input logic [7:0] d,input logic en,
  output wire [7:0] q_clean,
  output wire [7:0] q_open_in,
  output wire [7:0] q_open_out,
  output wire [7:0] q_omit_in,
  output wire [7:0] q_omit_out,
  output wire [7:0] q_floating_in,
  output wire [7:0] q_unused_out,
  output wire [7:0] q_narrow,
  output wire [7:0] q_wide,
  output wire [3:0] q_rx_shrink,
  output wire [11:0] q_rx_grow,
  output wire [7:0] q_tx_shrink,
  output wire [7:0] q_tx_grow,
  output wire [7:0] q_parent_in,
  output wire [3:0] q_parent_out,
  output wire [7:0] q_partial,
  output wire [7:0] q_alias_hole,
  output wire [7:0] q_alias_good,
  output wire [7:0] q_const_tie,
  output wire [7:0] q_select_ok,
  output wire [7:0] q_concat_ok,
  output wire [7:0] q_slice_pad,
  output wire [7:0] q_wire_in,
  output wire [7:0] q_wire_out);
  wire [7:0] link_clean;
  wire flag_clean;
  source_leaf #(.W(8)) u_tx_clean(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_clean), .flag(flag_clean));
  sink_leaf #(.W(8)) u_rx_clean(.clk_b(clk_b),.rst_n(rst_n),.data(link_clean), .valid(flag_clean),.y(q_clean));
  wire [7:0] link_open_in;
  wire flag_open_in;
  source_leaf #(.W(8)) u_tx_open_in(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_open_in), .flag(flag_open_in));
  sink_leaf #(.W(8)) u_rx_open_in(.clk_b(clk_b),.rst_n(rst_n),.data(link_open_in), .valid(),.y(q_open_in));
  wire [7:0] link_open_out;
  wire flag_open_out;
  source_leaf #(.W(8)) u_tx_open_out(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_open_out), .flag());
  sink_leaf #(.W(8)) u_rx_open_out(.clk_b(clk_b),.rst_n(rst_n),.data(link_open_out), .valid(en),.y(q_open_out));
  wire [7:0] link_omit_in;
  wire flag_omit_in;
  source_leaf #(.W(8)) u_tx_omit_in(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_omit_in), .flag(flag_omit_in));
  sink_leaf #(.W(8)) u_rx_omit_in(.clk_b(clk_b),.rst_n(rst_n),.data(link_omit_in),.y(q_omit_in));
  wire [7:0] link_omit_out;
  wire flag_omit_out;
  source_leaf #(.W(8)) u_tx_omit_out(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_omit_out));
  sink_leaf #(.W(8)) u_rx_omit_out(.clk_b(clk_b),.rst_n(rst_n),.data(link_omit_out), .valid(en),.y(q_omit_out));
  wire [7:0] link_floating_in;
  wire flag_floating_in;
  wire float_wire;
  source_leaf #(.W(8)) u_tx_floating_in(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_floating_in), .flag(flag_floating_in));
  sink_leaf #(.W(8)) u_rx_floating_in(.clk_b(clk_b),.rst_n(rst_n),.data(link_floating_in), .valid(float_wire),.y(q_floating_in));
  wire [7:0] link_unused_out;
  wire flag_unused_out;
  source_leaf #(.W(8)) u_tx_unused_out(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_unused_out), .flag(flag_unused_out));
  sink_leaf #(.W(8)) u_rx_unused_out(.clk_b(clk_b),.rst_n(rst_n),.data(link_unused_out), .valid(en),.y(q_unused_out));
  wire [3:0] link_narrow;
  wire flag_narrow;
  source_leaf #(.W(8)) u_tx_narrow(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_narrow), .flag(flag_narrow));
  sink_leaf #(.W(8)) u_rx_narrow(.clk_b(clk_b),.rst_n(rst_n),.data(link_narrow), .valid(flag_narrow),.y(q_narrow));
  wire [11:0] link_wide;
  wire flag_wide;
  source_leaf #(.W(8)) u_tx_wide(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_wide), .flag(flag_wide));
  sink_leaf #(.W(8)) u_rx_wide(.clk_b(clk_b),.rst_n(rst_n),.data(link_wide), .valid(flag_wide),.y(q_wide));
  wire [7:0] link_rx_shrink;
  wire flag_rx_shrink;
  source_leaf #(.W(8)) u_tx_rx_shrink(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_rx_shrink), .flag(flag_rx_shrink));
  sink_leaf #(.W(4)) u_rx_rx_shrink(.clk_b(clk_b),.rst_n(rst_n),.data(link_rx_shrink), .valid(flag_rx_shrink),.y(q_rx_shrink));
  wire [7:0] link_rx_grow;
  wire flag_rx_grow;
  source_leaf #(.W(8)) u_tx_rx_grow(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_rx_grow), .flag(flag_rx_grow));
  sink_leaf #(.W(12)) u_rx_rx_grow(.clk_b(clk_b),.rst_n(rst_n),.data(link_rx_grow), .valid(flag_rx_grow),.y(q_rx_grow));
  wire [7:0] link_tx_shrink;
  wire flag_tx_shrink;
  source_leaf #(.W(12)) u_tx_tx_shrink(.clk_a(clk_a),.rst_n(rst_n),.value({d[3:0], d}),.data(link_tx_shrink), .flag(flag_tx_shrink));
  sink_leaf #(.W(8)) u_rx_tx_shrink(.clk_b(clk_b),.rst_n(rst_n),.data(link_tx_shrink), .valid(flag_tx_shrink),.y(q_tx_shrink));
  wire [7:0] link_tx_grow;
  wire flag_tx_grow;
  source_leaf #(.W(4)) u_tx_tx_grow(.clk_a(clk_a),.rst_n(rst_n),.value(d[3:0]),.data(link_tx_grow), .flag(flag_tx_grow));
  sink_leaf #(.W(8)) u_rx_tx_grow(.clk_b(clk_b),.rst_n(rst_n),.data(link_tx_grow), .valid(flag_tx_grow),.y(q_tx_grow));
  wire [7:0] link_parent_in;
  wire flag_parent_in;
  source_leaf #(.W(8)) u_tx_parent_in(.clk_a(clk_a),.rst_n(rst_n),.value(d[3:0]),.data(link_parent_in), .flag(flag_parent_in));
  sink_leaf #(.W(8)) u_rx_parent_in(.clk_b(clk_b),.rst_n(rst_n),.data(link_parent_in), .valid(flag_parent_in),.y(q_parent_in));
  wire [7:0] link_parent_out;
  wire flag_parent_out;
  source_leaf #(.W(8)) u_tx_parent_out(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_parent_out), .flag(flag_parent_out));
  sink_leaf #(.W(8)) u_rx_parent_out(.clk_b(clk_b),.rst_n(rst_n),.data(link_parent_out), .valid(flag_parent_out),.y(q_parent_out));
  wire [7:0] link_partial;
  wire flag_partial;
  wire [7:0] a_partial;
  assign a_partial[5:0] = link_partial[5:0];
  source_leaf #(.W(8)) u_tx_partial(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_partial), .flag(flag_partial));
  sink_leaf #(.W(8)) u_rx_partial(.clk_b(clk_b),.rst_n(rst_n),.data(a_partial), .valid(flag_partial),.y(q_partial));
  wire [7:0] link_alias_hole;
  wire flag_alias_hole;
  wire [7:0] a_alias_hole;
  assign a_alias_hole[5:0] = link_alias_hole[5:0];
  wire [7:0] b_alias_hole = a_alias_hole;
  source_leaf #(.W(8)) u_tx_alias_hole(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_alias_hole), .flag(flag_alias_hole));
  sink_leaf #(.W(8)) u_rx_alias_hole(.clk_b(clk_b),.rst_n(rst_n),.data(b_alias_hole), .valid(flag_alias_hole),.y(q_alias_hole));
  wire [7:0] link_alias_good;
  wire flag_alias_good;
  wire [7:0] a_alias_good;
  assign a_alias_good[5:0] = link_alias_good[5:0];
  assign a_alias_good[7:6] = 2'b01;
  source_leaf #(.W(8)) u_tx_alias_good(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_alias_good), .flag(flag_alias_good));
  sink_leaf #(.W(8)) u_rx_alias_good(.clk_b(clk_b),.rst_n(rst_n),.data(a_alias_good), .valid(flag_alias_good),.y(q_alias_good));
  wire [7:0] link_const_tie;
  wire flag_const_tie;
  source_leaf #(.W(8)) u_tx_const_tie(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_const_tie), .flag(flag_const_tie));
  sink_leaf #(.W(8)) u_rx_const_tie(.clk_b(clk_b),.rst_n(rst_n),.data(link_const_tie), .valid(1'b1),.y(q_const_tie));
  wire [7:0] link_select_ok;
  wire flag_select_ok;
  source_leaf #(.W(8)) u_tx_select_ok(.clk_a(clk_a),.rst_n(rst_n),.value(d[7:0]),.data(link_select_ok), .flag(flag_select_ok));
  sink_leaf #(.W(8)) u_rx_select_ok(.clk_b(clk_b),.rst_n(rst_n),.data(link_select_ok), .valid(flag_select_ok),.y(q_select_ok));
  wire [7:0] link_concat_ok;
  wire flag_concat_ok;
  source_leaf #(.W(8)) u_tx_concat_ok(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_concat_ok), .flag(flag_concat_ok));
  sink_leaf #(.W(8)) u_rx_concat_ok(.clk_b(clk_b),.rst_n(rst_n),.data({link_concat_ok[3:0], link_concat_ok[7:4]}), .valid(flag_concat_ok),.y(q_concat_ok));
  wire [7:0] link_slice_pad;
  wire flag_slice_pad;
  source_leaf #(.W(8)) u_tx_slice_pad(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_slice_pad), .flag(flag_slice_pad));
  sink_leaf #(.W(8)) u_rx_slice_pad(.clk_b(clk_b),.rst_n(rst_n),.data(link_slice_pad[3:0]), .valid(flag_slice_pad),.y(q_slice_pad));
  wire [7:0] link_wire_in;
  wire flag_wire_in;
  wire [3:0] small_in = d[3:0];
  source_leaf #(.W(8)) u_tx_wire_in(.clk_a(clk_a),.rst_n(rst_n),.value(small_in),.data(link_wire_in), .flag(flag_wire_in));
  sink_leaf #(.W(8)) u_rx_wire_in(.clk_b(clk_b),.rst_n(rst_n),.data(link_wire_in), .valid(flag_wire_in),.y(q_wire_in));
  wire [7:0] link_wire_out;
  wire flag_wire_out;
  wire [3:0] small_out;
  assign q_wire_out = {small_out, small_out};
  source_leaf #(.W(8)) u_tx_wire_out(.clk_a(clk_a),.rst_n(rst_n),.value(d),.data(link_wire_out), .flag(flag_wire_out));
  sink_leaf #(.W(8)) u_rx_wire_out(.clk_b(clk_b),.rst_n(rst_n),.data(link_wire_out), .valid(flag_wire_out),.y(small_out));
endmodule
