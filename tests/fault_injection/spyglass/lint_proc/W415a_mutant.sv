module top(input logic a, input logic b, input logic s, output logic y);
  always @(*) begin
    y = a;
    if (s) y = b;
    y = a | b;
  end
endmodule
