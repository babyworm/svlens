module top(input logic clk, output int y);
  always_ff @(posedge clk) begin automatic int cnt = 0; cnt = cnt + 1; y <= cnt; end
endmodule
