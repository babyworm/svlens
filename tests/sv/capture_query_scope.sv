module cq_rising(input bit clk, d, en, output bit q);
  always_ff @(posedge clk)
    if (en) q <= d; else q <= ~d;
endmodule

module cq_falling(input bit clk, d, en, output bit q);
  always_ff @(negedge clk)
    if (en) q <= d; else q <= ~d;
endmodule

module cq_sink(input bit i); endmodule

module cq_rising_first(input bit clk, d, en);
  wire p, n;
  cq_rising  a(clk, d, en, p);
  cq_falling z(clk, d, en, n);
  wire ip = ~p, ineg = ~n;
  cq_sink pos_sink(ip), neg_sink(ineg);
endmodule

module cq_falling_first(input bit clk, d, en);
  wire p, n;
  cq_rising  z(clk, d, en, p);
  cq_falling a(clk, d, en, n);
  wire ip = ~p, ineg = ~n;
  cq_sink pos_sink(ip), neg_sink(ineg);
endmodule

module cq_async(input bit clk, rst_n, d, output bit q);
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) q <= 0; else q <= d;
endmodule

module cq_async_falling(input bit clk, rst, d, output bit q);
  always_ff @(posedge rst or negedge clk)
    if (rst) q <= 0; else q <= d;
endmodule

module cq_reset_top(input bit clk, rst_n, d);
  wire q, twin, falling, frozen, held, tied_inactive, sampled_low, reset_pulse;
  cq_async a(clk, rst_n, d, q), b(clk, rst_n, d, twin);
  cq_async_falling c(clk, ~rst_n, d, falling);
  cq_async no_clk(1'b0, rst_n, d, frozen), in_reset(clk, 1'b0, d, held);
  cq_async released(clk, 1'b1, d, tied_inactive);
  cq_async_falling clock_data(clk, ~rst_n, clk, sampled_low);
  cq_async high_data(clk, rst_n, 1'b1, reset_pulse);
  wire iq = ~q, it = ~twin, ic = ~falling, mismatch = q ^ twin;
  wire ifrozen = ~frozen, iheld = ~held, ireleased = ~tied_inactive;
  // Asserting reset can only clear q relative to the always-released twin.
  wire impossible = q & ~tied_inactive;
  wire ilow = ~sampled_low, ipulse = ~reset_pulse;
  cq_sink clock_data_sink(ilow), reset_pulse_sink(ipulse), masked_release(impossible);
  cq_sink first(iq), second(it), neg_sink(ic), masked(mismatch);
  cq_sink frozen_sink(ifrozen), held_sink(iheld), released_sink(ireleased);
endmodule

// Optional simulation oracle. Select cq_capture_tb with CAPTURE_QUERY_SIM defined.
`ifdef CAPTURE_QUERY_SIM
module cq_capture_tb;
  bit clk, rst_n, d;
  cq_rising_first p(clk, d, 1'b1);
  cq_falling_first n(clk, d, 1'b1);
  cq_reset_top r(clk, rst_n, d);
  initial begin
    rst_n = 1; #1; rst_n = 0; #1; rst_n = 1;
    for (int i = 0; i < 4; i++) begin
      d = i[0]; #1; clk = 1; #1;
      if ({p.pos_sink.i, n.pos_sink.i, r.first.i, r.second.i, r.released_sink.i} !== {5{~d}})
        $fatal(1, "rising data capture");
      clk = 0; #1;
      if ({p.neg_sink.i, n.neg_sink.i, r.neg_sink.i} !== {3{~d}})
        $fatal(1, "falling data capture");
      if ({r.masked.i, r.masked_release.i, r.reset_pulse_sink.i} !== 3'b000 ||
          {r.held_sink.i, r.frozen_sink.i, r.clock_data_sink.i} !== 3'b111)
        $fatal(1, "capture constraints");
      $display("d=%b pos=%b neg=%b async=%b twin_xor=%b", d, p.pos_sink.i, n.neg_sink.i, r.first.i, r.masked.i);
    end
    rst_n = 0; #1;
    if ({r.first.i, r.neg_sink.i, r.reset_pulse_sink.i} !== 3'b111 || r.masked_release.i !== 0)
      $fatal(1, "asynchronous assertion between clock edges");
  end
endmodule
`endif
