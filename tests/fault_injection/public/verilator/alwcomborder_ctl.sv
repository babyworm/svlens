module top(input logic a, input logic b, output logic y);
  logic t;
  always_comb begin
    t = a;
    y = t & b;
  end
endmodule
