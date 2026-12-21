// Test 91: Two gated copies of clk_a are declared in the SDC companion as
// divide-by-1 generated clocks of clk_a. They are one clock, so a direct
// transfer between the copies is a gated-clock INFO, not a related-clock
// CAUTION per branch pair.
//
// Expected: 0 violations, 0 cautions, 1 info, 1 crossing.

module declared_gated_clock_copy (
    input logic clk_a,
    input logic en_a,
    input logic en_b,
    input logic rst_n,
    input logic d_i,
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
        else q_o <= q_a;
endmodule
