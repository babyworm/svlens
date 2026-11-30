module top(input logic a, input logic b, output logic y);
  logic t;
  always_comb begin
    y = t & b;
    t = a;
  end
endmodule
