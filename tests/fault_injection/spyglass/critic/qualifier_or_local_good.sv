// Bundled data captured in clk_b under a synchronized valid (v2) combined
// with a clk_b-local flop (lq) by AND: v2 gates every load.
module top(input logic clk_a, clk_b, rst_n, input logic [7:0] din, input logic vld_a,
           output logic [7:0] dout);
  logic [7:0] ra; logic va, v1, v2, lq;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) begin ra <= '0; va <= 1'b0; end
    else begin va <= vld_a; if (vld_a) ra <= din; end
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {v2, v1} <= 2'b0; else {v2, v1} <= {v1, va};
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) lq <= 1'b0; else lq <= ~lq;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) dout <= '0; else if (v2 & lq) dout <= ra;
endmodule
