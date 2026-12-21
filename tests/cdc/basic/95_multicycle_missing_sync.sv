// Test 95: Direct FF-to-FF transfer between asynchronous clocks with a
// clock-to-clock set_multicycle_path in the SDC companion. The multicycle
// declaration is recorded on the crossing (setup 2, hold 1) but a timing
// exception is not synchronization: the crossing stays a VIOLATION.
//
// Expected: 1 violation, 0 cautions, 0 infos, 1 crossing.

module multicycle_missing_sync (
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
