module t_latch(input logic en, input logic d, output logic q);
  always @* begin
    if (en) q = d;      // no else -> latch inferred
  end
endmodule
