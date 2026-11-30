module top(input logic clk, input logic en, input logic d, output logic q);
  always @(posedge clk) begin
    if (en) q <= d;
  end
endmodule
