// Test 68: flop clocks produced by combinational logic whose net names do
// not look like clocks: a clock mux (`mclk`), a plain AND clock gate without
// a latch (`gclk`), and two clocks XORed together (`xclk`, inside a generate
// block). Each clocked flop gets an Ac_cdc05 violation.
//
// Expected: 3 violations (Ac_cdc05), 0 cautions, 0 info, 3 crossings.
module comb_clock_unnamed #(parameter bit UseXor = 1'b1) (
    input  logic clk_a,
    input  logic clk_b,
    input  logic sel,
    input  logic en,
    input  logic rst_n,
    input  logic d,
    output logic q_mux,
    output logic q_gate,
    output logic q_xor
);
    logic mclk, gclk;
    assign mclk = sel ? clk_b : clk_a;
    assign gclk = clk_a & en;

    always_ff @(posedge mclk or negedge rst_n)
        if (!rst_n) q_mux <= 1'b0;
        else        q_mux <= d;
    always_ff @(posedge gclk or negedge rst_n)
        if (!rst_n) q_gate <= 1'b0;
        else        q_gate <= d;

    if (UseXor) begin : g_xor
        wire xclk = clk_a ^ clk_b;
        always @(posedge xclk) q_xor <= d;
    end
endmodule
