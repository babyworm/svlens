module sync2(input logic clk, rst_n, d, output logic q);
  logic m;
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) {q,m} <= '0; else {q,m} <= {m,d};
endmodule

module top(input logic clk_a, clk_b, clk_c, rst_n, data_i, ctrl_i, output logic out, other);
  logic data_src, ctrl_src, data_sync, ctrl_sync;
  always_ff @(posedge clk_a) data_src <= data_i;
  always_ff @(posedge clk_c) ctrl_src <= ctrl_i;
  sync2 u_data(.clk(clk_b), .rst_n, .d(data_src), .q(data_sync));
  sync2 u_ctrl(.clk(clk_b), .rst_n, .d(ctrl_src), .q(ctrl_sync));
  always_ff @(posedge clk_b or negedge rst_n)
    if (!rst_n) {out,other} <= '0;
    else begin
      out <= data_sync;                  // CONTROL: data load is independent of ctrl_sync
      other <= ctrl_sync;
    end
endmodule
