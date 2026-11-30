module producer(input bit clk, input bit [127:0] d, output bit [127:0] q);
  always_ff @(posedge clk) q <= d;
endmodule
module sink(input bit [127:0] i);
endmodule
module operand_top(input bit clk, input bit [127:0] a);
  bit [127:0] value, transformed, bus;
  producer source_i(clk, a, value);
  assign transformed = value ^ 128'hdeadbeef00112233;
  assign bus = transformed ^ transformed;
  sink sink_i(bus);
endmodule
