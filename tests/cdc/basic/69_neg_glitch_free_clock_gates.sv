// Test 69 (negative for 68): clock structures that cannot glitch. An
// inverted clock, an inline latch-based clock gate, and a glitch-free clock
// switch whose enables are falling-edge flops of their own clocks. None of
// them is an Ac_cdc05 hazard. The switch's cross-coupled enables are real
// single-flop crossings and stay reported (2 violations, 2 cautions).
//
// Expected: 2 violations, 2 cautions, 0 info, 4 crossings.
module neg_glitch_free_clock_gates (
    input  logic clk_a,
    input  logic clk_b,
    input  logic sel,
    input  logic en,
    input  logic rst_n,
    input  logic d,
    output logic q_inv,
    output logic q_icg,
    output logic q_sw
);
    logic nclk;
    assign nclk = ~clk_a;
    always_ff @(posedge nclk or negedge rst_n)
        if (!rst_n) q_inv <= 1'b0;
        else        q_inv <= d;

    logic en_l, gclk;
    always_latch if (!clk_a) en_l = en;
    assign gclk = clk_a & en_l;
    always_ff @(posedge gclk or negedge rst_n)
        if (!rst_n) q_icg <= 1'b0;
        else        q_icg <= d;

    logic ena1, ena2, enb1, enb2, sclk;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) ena1 <= 1'b1; else ena1 <= ~sel & ~enb2;
    always_ff @(negedge clk_a or negedge rst_n) if (!rst_n) ena2 <= 1'b1; else ena2 <= ena1;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) enb1 <= 1'b0; else enb1 <= sel & ~ena2;
    always_ff @(negedge clk_b or negedge rst_n) if (!rst_n) enb2 <= 1'b0; else enb2 <= enb1;
    assign sclk = (clk_a & ena2) | (clk_b & enb2);
    always_ff @(posedge sclk or negedge rst_n)
        if (!rst_n) q_sw <= 1'b0;
        else        q_sw <= d;
endmodule
