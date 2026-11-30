interface member_lanes;
  bit [3:0] data;
  wire [3:0] inverted = ~data;
  wire even = ~data[0];
  wire odd = ~data[3];
  modport send(output data);
  modport recv(input inverted, even, odd);
endinterface

module member_read(member_lanes.recv p);
endmodule

module member_direct(member_lanes.send p, input bit [3:0] d);
  assign p.data = d;
endmodule

module member_split(member_lanes.send p, input bit [3:0] d);
  assign p.data[3:2] = d[3:2];
  assign p.data[1:0] = d[1:0];
endmodule

module member_clocked(member_lanes.send p, input bit clk, input bit [3:0] d);
  always_ff @(posedge clk) p.data <= d;
endmodule

module member_comb(member_lanes.send p, input bit [3:0] d, input bit sel);
  always_comb begin
    if (sel) p.data = ~d;
    else p.data = d;
  end
endmodule

module member_parity #(parameter int N = 0)(member_lanes.send p, input bit [1:0] d);
  assign {p.data[N+2], p.data[N]} = d;
endmodule

module attributed_members(input bit clk, sel, input bit [3:0] d);
  member_lanes a(), b(), c(), e(), mixed();
  member_direct whole(a,d);
  member_split split_driver(b,d);
  member_clocked sampled(c,clk,d);
  member_comb comb_driver(e,d,sel);
  member_read ra(a), rb(b), rc(c), re(e), rm(mixed);
  member_parity #(0) even_writer(mixed,d[1:0]);
  member_parity #(1) odd_writer(mixed,d[3:2]);
endmodule

module binding_source(input bit d, output bit q);
  assign q = d;
endmodule

module binding_sink #(parameter int W = 1)(input bit [W-1:0] i);
endmodule

module attributed_actuals(input bit d, e);
  bit q, s;
  binding_source data_pin(d,q), select_pin(e,s);
  wire named = ~q;
  binding_sink named_sink(named), inline_sink(~q), masked(q ^ q);
  binding_sink gated(s & q), decision(s ? q : ~q), same_arms(s ? q : q);
  binding_sink #(2) mixed({s, q ^ q}), both({s, ~q});
endmodule

module binding_ff(input bit clk, d, output bit q);
  always_ff @(posedge clk) q <= d;
endmodule

module binding_wrapper(input bit clk, d);
  bit q;
  binding_ff ff(clk,d,q);
  wire y = ~q;
  binding_sink sink(y);
endmodule

module binding_pair(input bit d, output bit [1:0] q);
  assign q = {1'b0,d};
endmodule

module attributed_split_port(input bit clk,d);
  bit hi,lo;
  binding_pair split_driver(d,{hi,lo});
  bit hi_alias, lo_alias;
  assign hi_alias = hi;
  assign lo_alias = lo;
  binding_wrapper constant_lane(clk,hi), live_lane(clk,lo);
  binding_wrapper alias_constant(clk,hi_alias), alias_live(clk,lo_alias);
endmodule

module binding_scatter(input bit [1:0] d, output bit [1:0] q);
  assign q = d;
endmodule

module attributed_scatter(input bit [3:0] d);
  bit [3:0] lanes;
  binding_scatter even_pin(d[1:0], {lanes[2],lanes[0]});
  binding_scatter odd_pin(d[3:2], {lanes[3],lanes[1]});
  wire named_even = ~lanes[2];
  binding_sink named_sink(named_even), inline_odd(~lanes[1]);
  binding_sink #(2) mixed({~lanes[0], lanes[3] ^ lanes[3]});
endmodule

module binding_opaque(input bit d, output bit q);
  always_latch if (d) q = d;
endmodule

module attributed_plain_lane(input bit d, e);
  bit q, held;
  binding_source data_pin(d,q);
  binding_opaque latch_pin(e,held);
  wire inverted = ~q;
  binding_sink #(2) named_sink({held,inverted}), inline_sink({held,~q});
endmodule
