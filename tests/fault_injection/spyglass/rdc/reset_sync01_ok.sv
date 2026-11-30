module rst_sync2(input logic clk, rst_in_n, output logic rst_out_n);
  logic s1;
  always_ff @(posedge clk or negedge rst_in_n) if (!rst_in_n) begin s1 <= 1'b0; rst_out_n <= 1'b0; end else begin s1 <= 1'b1; rst_out_n <= s1; end
endmodule
module rst_xdom(input logic clk_a, clk_b, rst_n, da, db, output logic qa, qb);
  logic rst_a_s_n, rst_b_s_n;
  rst_sync2 u_sa(.clk(clk_a), .rst_in_n(rst_n), .rst_out_n(rst_a_s_n));
  rst_sync2 u_sb(.clk(clk_b), .rst_in_n(rst_n), .rst_out_n(rst_b_s_n));
  always_ff @(posedge clk_a or negedge rst_a_s_n) if (!rst_a_s_n) qa <= 1'b0; else qa <= da;
  always_ff @(posedge clk_b or negedge rst_b_s_n) if (!rst_b_s_n) qb <= 1'b0; else qb <= db;
endmodule
