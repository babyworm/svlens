module top(input logic en, input logic [3:0] d, output logic [3:0] y);
  always_latch if (en) y = d;
endmodule
