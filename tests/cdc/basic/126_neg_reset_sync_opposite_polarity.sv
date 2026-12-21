// Test 126 (negative pair for 80): a constant-load first stage and a
// copying second stage reset by the same foreign FF, but at opposite
// asserted levels -- ff1 on negedge rst_gen_q, ff2 on posedge
// rst_gen_q. When rst_gen_q falls, ff1 changes asynchronously while
// ff2's reset releases, so this is not an async-assert / sync-deassert
// chain and neither stage is exempt from Ac_cdc06.
//
// Expected: 2 violations, 0 cautions, 0 infos, 2 crossings.

module neg_reset_sync_opposite_polarity (
    input  logic clk_a, input logic clk_b, input logic por_n,
    input  logic halt_req, output logic q
);
    logic rst_gen_q, ff1, ff2;
    always_ff @(posedge clk_a or negedge por_n)
        if (!por_n) rst_gen_q <= 1'b0; else rst_gen_q <= halt_req;
    always_ff @(posedge clk_b or negedge rst_gen_q)
        if (!rst_gen_q) ff1 <= 1'b0; else ff1 <= 1'b1;
    always_ff @(posedge clk_b or posedge rst_gen_q)
        if (rst_gen_q) ff2 <= 1'b1; else ff2 <= ff1;
    assign q = ff2;
endmodule
