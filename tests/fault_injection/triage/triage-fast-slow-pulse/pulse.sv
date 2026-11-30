module top(input logic clk_f, input logic clk_s, input logic rst_n, input logic d, output logic q);
  logic p;
  logic s1, s2;
  always_ff @(posedge clk_f or negedge rst_n)
    if (!rst_n) p <= 1'b0; else p <= d & ~p; // 1-cycle pulse
  always_ff @(posedge clk_s or negedge rst_n)
    if (!rst_n) begin s1 <= 0; s2 <= 0; end else begin s1 <= p; s2 <= s1; end
  assign q = s2;
endmodule
