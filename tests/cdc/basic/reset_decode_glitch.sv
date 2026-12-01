module reset_decode_sink(input logic clk_i, rst_ni, d_i, output logic q_o);
  always_ff @(posedge clk_i or negedge rst_ni)
    if (rst_ni) q_o <= d_i;
    else q_o <= 1'b0;
endmodule

module reset_decode_glitch(
    input logic clk_i, rst_ni, d_i, e_i, cfg_i,
    output logic cmp_o, reduce_o, scalar_o, masked_o, step_o, repeated_o, static_o, inv_o, sync_o,
                 disabled_o, primary_o, copied_o, lockstep_o
);
  logic [1:4] count_q;
  logic a_q, b_q, copy_q;
  bit [1:0] toggles_q;
  always_ff @(posedge clk_i or negedge rst_ni)
    if (!rst_ni) count_q <= '0;
    else count_q <= count_q + 4'd2;
  always_ff @(posedge clk_i) begin
    a_q <= d_i;
    b_q <= e_i;
    copy_q <= d_i;
  end
  always_ff @(posedge clk_i) toggles_q <= ~toggles_q;

  logic rst_cmp_n, rst_reduce, rst_scalar_n;
  wire cmp_decode_n = !(count_q[1:2] == 2'b11);
  if (1) begin : gen_decode
    wire reduce_decode = |(count_q & 4'b0110);
  end
  wire inverted_count_bit = ~count_q[1];
  wire scalar_decode_n = ~(cfg_i & a_q & b_q & inverted_count_bit);
`ifdef REGISTER_RESET_DECODE
  always_ff @(posedge clk_i) begin
    rst_cmp_n <= cmp_decode_n;
    rst_reduce <= gen_decode.reduce_decode;
    rst_scalar_n <= scalar_decode_n;
  end
`else
  assign rst_cmp_n = cmp_decode_n;
  assign rst_reduce = gen_decode.reduce_decode;
  assign rst_scalar_n = scalar_decode_n;
`endif
  reset_decode_sink u_cmp(clk_i, rst_cmp_n, d_i, cmp_o);
  // A reset event and matching load can identify an active-high pin without a reset name.
  wire clear = rst_reduce;
  always_ff @(posedge clk_i or posedge clear)
    if (clear) reduce_o <= 1'b0;
    else reduce_o <= d_i;
  reset_decode_sink u_scalar(clk_i, rst_scalar_n, d_i, scalar_o);

  wire rst_masked_n = ~|(count_q & 4'b0010);
  wire rst_step_n = ~(count_q[3] & count_q[4]); // Low bit is invariant with a step of two.
  wire same_bit = count_q[1];
  wire rst_repeated_n = ~(same_bit & count_q[1]);
  wire rst_static_n = ~(rst_ni & cfg_i & a_q);
  wire rst_inv_n = ~count_q[2];
  localparam logic Enabled = 1'b0;
  wire rst_disabled_n = ~(Enabled & a_q & b_q);
  wire rst_copied_n = ~(a_q & copy_q);
  wire rst_lockstep_n = ~&toggles_q;
  reset_decode_sink u_masked(clk_i, rst_masked_n, d_i, masked_o);
  reset_decode_sink u_step(clk_i, rst_step_n, d_i, step_o);
  reset_decode_sink u_repeated(clk_i, rst_repeated_n, d_i, repeated_o);
  reset_decode_sink u_static(clk_i, rst_static_n, d_i, static_o);
  reset_decode_sink u_inv(clk_i, rst_inv_n, d_i, inv_o);
  reset_decode_sink u_disabled(clk_i, rst_disabled_n, d_i, disabled_o);
  reset_decode_sink u_primary(clk_i, rst_ni, d_i, primary_o);
  reset_decode_sink u_copied(clk_i, rst_copied_n, d_i, copied_o);
  reset_decode_sink u_lockstep(clk_i, rst_lockstep_n, d_i, lockstep_o);
  always_ff @(posedge clk_i)
    if (!cmp_decode_n) sync_o <= 1'b0;
    else sync_o <= d_i;
endmodule
