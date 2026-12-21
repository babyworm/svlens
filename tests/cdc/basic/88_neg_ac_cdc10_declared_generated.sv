// Test 88: Negative pair for Ac_cdc10. Same registered-data clock as
// fixture 87, but the SDC companion declares it as a generated clock, so
// the declaration carries the timing intent and Ac_cdc10 stays silent.
//
// Expected: 0 violations, 0 cautions, 0 infos, 0 crossings.

module neg_ac_cdc10_declared_generated (
    input logic src_clk,
    input logic rst_n,
    input logic data_i,
    input logic payload_i,
    output logic q_o
);
    logic data_pulse;
    always_ff @(posedge src_clk or negedge rst_n)
        if (!rst_n) data_pulse <= 1'b0;
        else data_pulse <= data_i;

    always_ff @(posedge data_pulse or negedge rst_n)
        if (!rst_n) q_o <= 1'b0;
        else q_o <= payload_i;
endmodule
