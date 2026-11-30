module rst_syncc(input logic clk, rst_in_n, tm, output logic rst_out_n);
  logic s1;
  always_ff @(posedge clk or negedge rst_in_n) if (!rst_in_n) begin s1 <= 1'b0; rst_out_n <= 1'b0; end else begin s1 <= 1'b1; rst_out_n <= s1 & ~tm; end
endmodule
module rst_combo(input logic clk_a, rst_n, tm, d, output logic q);
  logic rst_s_n;
  rst_syncc u_sync(.clk(clk_a), .rst_in_n(rst_n), .tm(tm), .rst_out_n(rst_s_n));
  always_ff @(posedge clk_a or negedge rst_s_n) if (!rst_s_n) q <= 1'b0; else q <= d;
endmodule
