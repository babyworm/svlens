module sub(input logic en, d, output logic q);
  always @* if (en) q = d;
endmodule
module top(input logic en, d, output logic q); sub u(.en(en), .d(d), .q(q)); endmodule
