// Test 85: Positive pair for Ac_cdc09. A clk_b flop samples the clk_a clock
// net itself as data.
//
// Expected: 0 violations, 1 caution (Ac_cdc09), 0 infos, 1 crossing.

module ac_cdc09_clock_as_data (
    input logic clk_a,
    input logic clk_b,
    input logic rst_n,
    output logic q_o
);
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) q_o <= 1'b0;
        else q_o <= clk_a;
endmodule
