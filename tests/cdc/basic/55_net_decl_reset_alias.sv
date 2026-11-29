// Test 55: Fixture 19 with the generated reset renamed through a net
// declaration assignment. The alias must not hide the FF-generated async
// reset that crosses from clk_a into clk_b without a deassert synchronizer.
// Expected: 1 CAUTION (Ac_cdc06) on rst_gen_q -> consumer_q, 1 crossing.

module net_decl_reset_alias (
    input  logic clk_a,
    input  logic clk_b,
    input  logic por_n,
    input  logic halt_req,
    output logic q_out
);

    logic rst_gen_q;

    always_ff @(posedge clk_a or negedge por_n) begin
        if (!por_n)
            rst_gen_q <= 1'b0;
        else
            rst_gen_q <= halt_req;
    end

    wire rst_b_n = rst_gen_q;
    logic consumer_q;

    always_ff @(posedge clk_b or negedge rst_b_n) begin
        if (!rst_b_n)
            consumer_q <= 1'b0;
        else
            consumer_q <= ~consumer_q;
    end

    assign q_out = consumer_q;

endmodule
