module t_w415a(input logic s, input logic a, input logic b, output logic y);
  always_comb begin
    y = a;
    if (s) y = b;
    y = a ^ b;          // unconditional reassignment overrides prior ones in same block
  end
endmodule
