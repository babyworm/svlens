// Test 96: Negative pair for fixture 95. A pin-targeted
// set_multicycle_path cannot annotate a whole clock-domain pair, so it
// is skipped with a warning and the crossing carries no multicycle
// record. It stays a VIOLATION either way.
//
// Expected: 1 violation, 0 cautions, 0 infos, 1 crossing.

module neg_multicycle_pin_selector (
    input logic clk_a,
    input logic clk_b,
    input logic rst_n,
    input logic d_i,
    output logic q_o
);
    logic q_a;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) q_a <= 1'b0;
        else q_a <= d_i;

    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) q_o <= 1'b0;
        else q_o <= q_a;
endmodule
