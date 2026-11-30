module rst_glitch(input logic clk, rst_n, d, output logic q);
  logic [1:0] cnt; logic rst_int_n;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) cnt <= 2'd0; else cnt <= cnt + 2'd1;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) rst_int_n <= 1'b1; else rst_int_n <= ~(cnt[0] & cnt[1]);
  always_ff @(posedge clk or negedge rst_int_n) if (!rst_int_n) q <= 1'b0; else q <= d;
endmodule
