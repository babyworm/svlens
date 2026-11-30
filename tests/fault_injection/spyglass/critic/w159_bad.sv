module top(input logic a, input logic b, output logic y);
  always_comb begin
    if (1'b1) y = a;   // constant condition
    else      y = b;
  end
endmodule
