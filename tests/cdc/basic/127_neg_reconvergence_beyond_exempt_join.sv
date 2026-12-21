// Test 127 (negative): an exempt join must not swallow an arrival.
// a_q (clk_a) and b1_q (clk_b) reconverge at mid_q in clk_dst; their
// launch domains are asynchronous, so that join is ordinary logic.
// But b1_q and b2_q share the clk_b launch domain, and b1's arrival
// reaches out_q through mid_q, where it reconverges with b2's
// synchronizer: that same-launch-domain join is Ac_cdc03 even though
// b1 first met an already-occupied bit at mid_q.
//
// Expected: 0 violations, 2 cautions, 1 info, 3 crossings.

module neg_reconvergence_beyond_exempt_join (
    input logic clk_a, input logic clk_b, input logic clk_dst,
    input logic rst_n, input logic d_a, input logic d_b1, input logic d_b2,
    output logic q
);
    logic a_q, b1_q, b2_q;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) a_q <= 1'b0; else a_q <= d_a;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin b1_q <= 1'b0; b2_q <= 1'b0; end
        else begin b1_q <= d_b1; b2_q <= d_b2; end

    logic a_s1, a_s2, b1_s1, b1_s2, b2_s1, b2_s2, mid_q, out_q;
    always_ff @(posedge clk_dst or negedge rst_n)
        if (!rst_n) begin
            a_s1 <= 1'b0; a_s2 <= 1'b0;
            b1_s1 <= 1'b0; b1_s2 <= 1'b0;
            b2_s1 <= 1'b0; b2_s2 <= 1'b0;
            mid_q <= 1'b0; out_q <= 1'b0;
        end else begin
            a_s1 <= a_q;   a_s2 <= a_s1;
            b1_s1 <= b1_q; b1_s2 <= b1_s1;
            b2_s1 <= b2_q; b2_s2 <= b2_s1;
            mid_q <= a_s2 ^ b1_s2;
            out_q <= mid_q ^ b2_s2;
        end
    assign q = out_q;
endmodule
