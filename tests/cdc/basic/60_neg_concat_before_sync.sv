// Test 60 (negative): a pure concatenation is wiring, not combinational
// logic. Padding a single source FF with a constant before the first sync
// stage must not be reported as Ac_cdc02 comb-before-sync.
//
// Expected: 0 violations, 1 INFO (two-FF synchronized), 1 crossing.
module neg_concat_before_sync (
    input  logic       clk_a,
    input  logic       clk_b,
    input  logic       rst_n,
    input  logic       d,
    output logic [1:0] q
);
    logic       src_q;
    logic [1:0] padded, s1, s2;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) src_q <= 1'b0;
        else        src_q <= d;

    assign padded = {1'b0, src_q};

    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin
            s1 <= '0;
            s2 <= '0;
        end else begin
            s1 <= padded;
            s2 <= s1;
        end
    assign q = s2;
endmodule
