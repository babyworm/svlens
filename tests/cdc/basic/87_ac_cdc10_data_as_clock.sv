// Test 87: Positive pair for Ac_cdc10. A registered data signal clocks a
// flop with no generated-clock declaration anywhere.
//
// Expected: 0 violations, 1 caution (Ac_cdc10), 0 infos, 1 crossing.

module ac_cdc10_data_as_clock (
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
