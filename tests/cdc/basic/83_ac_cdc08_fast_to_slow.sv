// Test 83: Positive pair for Ac_cdc08. A fast-domain flop is captured
// directly by the generated divide-by-2 clock (SDC companion declares the
// periods and the generated clock). The related-clock crossing is a
// CAUTION and its recommendation carries the Ac_cdc08 fast-to-slow
// stability hint: the source can change twice per destination cycle.
//
// Expected: 0 violations, 1 caution, 0 infos, 1 crossing.

module ac_cdc08_divider_cell (input logic clk_i, rst_n, output logic clk_o);
    always_ff @(posedge clk_i or negedge rst_n)
        if (!rst_n) clk_o <= 1'b0;
        else clk_o <= ~clk_o;
endmodule

module ac_cdc08_fast_to_slow (
    input logic clk_fast,
    input logic rst_n,
    input logic d_i,
    output logic q_o
);
    logic clk_slow;
    ac_cdc08_divider_cell u_div (.clk_i(clk_fast), .rst_n, .clk_o(clk_slow));

    logic fast_q;
    always_ff @(posedge clk_fast or negedge rst_n)
        if (!rst_n) fast_q <= 1'b0;
        else fast_q <= d_i;

    always_ff @(posedge clk_slow or negedge rst_n)
        if (!rst_n) q_o <= 1'b0;
        else q_o <= fast_q;
endmodule
