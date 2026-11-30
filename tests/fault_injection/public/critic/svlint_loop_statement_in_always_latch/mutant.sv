module top(input logic en, input logic [3:0] a, output logic [3:0] y);
  always_latch begin
    if (en) for (int i = 0; i < 4; i++) y[i] = a[i];
  end
endmodule
