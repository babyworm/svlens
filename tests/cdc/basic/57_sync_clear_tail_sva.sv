// SVA label of a shortened flop-chain assertion. A 2-FF chain is followed
// by a third stage with a synchronous clear. A clear to a constant does not
// stop the chain, so it counts 3 stages (three_ff, sync_stages 3), but the
// stage-transfer assertion cannot state stage 3 as a plain transfer and
// checks stages 1-2 only. Its id still names the chain's sync_stages
// (cdc_INFO_1_3ff, never _2ff), and a comment above the property says which
// stages it checks.
// Expected: 1 crossing, INFO three_ff, sync_stages 3, SVA id cdc_INFO_1_3ff.

module sync_clear_tail_sva (
    input  logic clk_a,
    input  logic clk_b,
    input  logic clr,
    input  logic d,
    output logic q
);
    logic a_q, s1, s2, s3;
    always_ff @(posedge clk_a) a_q <= d;
    always_ff @(posedge clk_b) begin
        s1 <= a_q;
        s2 <= s1;
    end
    always_ff @(posedge clk_b) begin
        if (clr) s3 <= 1'b0;
        else     s3 <= s2;
    end
    assign q = s3;
endmodule
