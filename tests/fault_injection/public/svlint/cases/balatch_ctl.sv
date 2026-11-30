module sub(input logic en, input logic d, output logic q);
  always_latch if (en) q <= d;
endmodule
module top(input logic en, input logic d, output logic q);
  sub u_sub(.en(en), .d(d), .q(q));
endmodule
