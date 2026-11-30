module top(input logic a, input logic b, input logic c, output logic y);
  always @(a or b or c) begin
    y = a & b;
  end
endmodule
