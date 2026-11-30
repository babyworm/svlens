module top(input logic a, input logic b, input logic s, output logic y);
  always @(a or b or s) begin
    if (s) y = a; else y = b;
  end
endmodule
