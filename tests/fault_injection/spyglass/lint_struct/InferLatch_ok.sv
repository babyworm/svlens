module t_latch(input logic en, input logic d, output logic q);
  always @* begin
    if (en) q = d;
    else    q = 1'b0;
  end
endmodule
