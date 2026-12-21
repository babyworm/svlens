// Test 94: Control pair for fixture 93. Combinational logic feeding a
// real 2-FF synchronizer between asynchronous clocks is exactly
// Ac_cdc02 and must keep that rule.
//
// Expected: 0 violations, 1 caution, 0 infos, 1 crossing.

module comb_before_sync_rule (
    input logic clk_a,
    input logic clk_b,
    input logic rst_n,
    input logic d_i,
    input logic mask_i,
    output logic q_o
);
    logic q_a, sync_ff1, glitch_wire;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) q_a <= 1'b0;
        else q_a <= d_i;

    assign glitch_wire = q_a & mask_i;

    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin
            sync_ff1 <= 1'b0;
            q_o <= 1'b0;
        end else begin
            sync_ff1 <= glitch_wire;
            q_o <= sync_ff1;
        end
endmodule
