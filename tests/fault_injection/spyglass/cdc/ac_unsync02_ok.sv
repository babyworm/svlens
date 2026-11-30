module top(input logic clk_a, clk_b, rst_n, input logic [7:0] din, input logic vld_a,
           output logic [7:0] dout);
  logic [7:0] ra; logic va, v1, v2;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) begin ra <= '0; va <= 1'b0; end
    else begin va <= vld_a; if (vld_a) ra <= din; end
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {v2,v1} <= '0; else {v2,v1} <= {v1,va};
  // bus qualified by a 2-flop synchronized enable (mux/enable synchronizer)
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) dout <= '0; else if (v2) dout <= ra;
endmodule
