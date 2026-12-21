// Test 116 (guard, FP pattern 5): a module merely NAMED
// prim_clock_div whose output actually toggles on an unrelated
// clock.  The divider name alone is not related-clock evidence:
// the structural root of clk_o is ambiguous (the prim_clock_div
// clk_i -> clk_o edge claims clk_io_i, the toggle flop proves
// clk_alt_i), so no root is established and the capture in the
// clk_io_i domain stays an asynchronous VIOLATION, exactly as in
// fixture 115.  Only a divider/gate structure whose output root
// resolves uniquely to the capture clock's root (fixture 114)
// becomes a divided CAUTION.
//
// Expected: 1 violation, 0 cautions, 0 infos, 1 crossing.

module prim_clock_div (
    input  logic clk_i,
    input  logic clk_alt_i,
    input  logic rst_ni,
    output logic clk_o
);
    // Not a divider of clk_i at all: toggles on clk_alt_i.
    always_ff @(posedge clk_alt_i or negedge rst_ni)
        if (!rst_ni) clk_o <= 1'b0;
        else         clk_o <= ~clk_o;
endmodule

module neg_fake_clock_div (
    input  logic clk_io_i,
    input  logic clk_alt_i,
    input  logic rst_ni,
    input  logic d_i,
    output logic q_o
);
    logic clk_div;
    prim_clock_div u_div (
        .clk_i(clk_io_i), .clk_alt_i, .rst_ni, .clk_o(clk_div));

    logic reg_q;
    always_ff @(posedge clk_div or negedge rst_ni)
        if (!rst_ni) reg_q <= 1'b0;
        else         reg_q <= d_i;

    always_ff @(posedge clk_io_i or negedge rst_ni)
        if (!rst_ni) q_o <= 1'b0;
        else         q_o <= reg_q;
endmodule
