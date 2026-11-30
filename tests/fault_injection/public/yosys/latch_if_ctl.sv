module sub(input logic en, d, output logic q);
  always @* if (en) q = d; else q = 1'b0;
endmodule
module top(input logic en, d, output logic q); sub u(.en(en), .d(d), .q(q)); endmodule
