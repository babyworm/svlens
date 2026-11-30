module top(input logic clk, input logic a, input logic b, output logic q, output logic y);
  always @(posedge clk) begin
    y = a & b;
    q <= y;
  end
endmodule
