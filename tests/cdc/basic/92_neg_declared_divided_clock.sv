// Test 92: Negative pair for fixture 91. Two gated copies of clk_a are declared in the SDC companion as
// divide-by-1 and divide-by-2 generated clocks of clk_a, so a direct
// transfer between them is a related-clock CAUTION, not a gated-clock
// INFO.
//
// Expected: 0 violations, 1 caution, 0 infos, 1 crossing.

module neg_declared_divided_clock (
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
