// Test 84: Negative pair for Ac_cdc08. Same generated divide-by-2 clock as
// fixture 83, but the transfer runs slow-to-fast: the source is stable for
// a whole destination cycle, so the Ac_cdc08 hint must not appear. The
// related-clock crossing itself stays a CAUTION.
//
// Expected: 0 violations, 1 caution, 0 infos, 1 crossing.

module neg_ac_cdc08_divider_cell (input logic clk_i, rst_n, output logic clk_o);
    always_ff @(posedge clk_i or negedge rst_n)
        if (!rst_n) clk_o <= 1'b0;
        else clk_o <= ~clk_o;
endmodule

module neg_ac_cdc08_slow_to_fast (
    input logic clk_fast,
    input logic rst_n,
    input logic d_i,
    output logic q_o
);
    logic clk_slow;
    neg_ac_cdc08_divider_cell u_div (.clk_i(clk_fast), .rst_n, .clk_o(clk_slow));

    logic slow_q;
    always_ff @(posedge clk_slow or negedge rst_n)
        if (!rst_n) slow_q <= 1'b0;
        else slow_q <= d_i;

    always_ff @(posedge clk_fast or negedge rst_n)
        if (!rst_n) q_o <= 1'b0;
        else q_o <= slow_q;
endmodule
