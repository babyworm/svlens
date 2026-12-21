// Test 93: Combinational logic on a related-clock (divided) crossing with
// no synchronizer. The finding is the related-clock transfer itself
// (Ac_cdc01 CAUTION, with the Ac_cdc08 fast-to-slow hint); the logic is a
// secondary hazard, not "logic before a sync FF" (Ac_cdc02) -- there is
// no sync FF here, and relabeling hid the clock relationship.
//
// Expected: 0 violations, 1 caution, 0 infos, 1 crossing.

module related_clock_comb_logic (
    input logic clk_a,
    input logic en_a,
    input logic en_b,
    input logic rst_n,
    input logic d_i,
    input logic mask_i,
    output logic q_o
);
    logic clk_gated_a, clk_gated_b;
    assign clk_gated_a = clk_a & en_a;
    assign clk_gated_b = clk_a & en_b;

    logic q_a;
    always_ff @(posedge clk_gated_a or negedge rst_n)
        if (!rst_n) q_a <= 1'b0;
        else q_a <= d_i;

    always_ff @(posedge clk_gated_b or negedge rst_n)
        if (!rst_n) q_o <= 1'b0;
        else q_o <= q_a & mask_i;
endmodule
