// Test 58: a continuous driver that lives inside a generate block still
// feeds the synchronizer. The comb AND before the first sync stage must be
// seen through the generate scope.
//
// Expected: 1 CAUTION (Ac_cdc02 combinational logic before sync), 1 crossing.
module gen_block_comb_before_sync #(parameter bit UseGate = 1'b1) (
    input  logic clk_a,
    input  logic clk_b,
    input  logic rst_n,
    input  logic d,
    input  logic en,
    output logic q
);
    logic src_q, en_q, s1, s2;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin
            src_q <= 1'b0;
            en_q  <= 1'b0;
        end else begin
            src_q <= d;
            en_q  <= en;
        end

    logic mid;
    if (UseGate) begin : g_gate
        assign mid = src_q & en_q;
    end else begin : g_pass
        assign mid = src_q;
    end

    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin
            s1 <= 1'b0;
            s2 <= 1'b0;
        end else begin
            s1 <= mid;
            s2 <= s1;
        end
    assign q = s2;
endmodule
