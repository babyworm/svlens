module top(input logic clk, input logic en, input logic d, output logic q);
  always @(posedge clk or en) begin
    if (en) q <= d;
  end
endmodule
