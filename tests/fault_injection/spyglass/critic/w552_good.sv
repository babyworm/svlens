module top(input logic clk, input logic a, input logic b, output logic [1:0] q);
  always @(posedge clk) begin
    q[0] <= a;
    q[1] <= b;
  end
endmodule
