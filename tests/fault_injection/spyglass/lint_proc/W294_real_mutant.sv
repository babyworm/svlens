module top(input logic clk, input logic [7:0] d, output logic [7:0] q);
  real r;
  always @(posedge clk) begin
    r = d * 0.5;
    q <= $rtoi(r);
  end
endmodule
