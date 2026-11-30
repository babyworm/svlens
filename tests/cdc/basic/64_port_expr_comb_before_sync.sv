// Test 64: the synchronizer input port is connected to an expression that
// gates the crossing signal with a destination-domain flop. The port
// expression must be resolved in the parent scope so the logic in front of
// the first sync stage is seen (Ac_glitch01-style). The second instance is
// connected to a plain source FF and stays a clean 2FF crossing.
//
// Expected: 0 violations, 1 CAUTION (Ac_cdc02), 1 INFO, 2 crossings.
module sync64 (
    input  logic clk,
    input  logic rst_n,
    input  logic d,
    output logic q
);
    logic m;
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) {q, m} <= 2'b0;
        else        {q, m} <= {m, d};
endmodule

module port_expr_comb_before_sync (
    input  logic clk_a,
    input  logic clk_b,
    input  logic clk_c,
    input  logic rst_n,
    input  logic x,
    input  logic y,
    input  logic en,
    output logic z0,
    output logic z1
);
    logic xa, yc, eb;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) xa <= 1'b0;
        else        xa <= x;
    always_ff @(posedge clk_c or negedge rst_n)
        if (!rst_n) yc <= 1'b0;
        else        yc <= y;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) eb <= 1'b0;
        else        eb <= en;

    sync64 u_gated (.clk(clk_b), .rst_n, .d(xa & eb), .q(z0));
    sync64 u_clean (.clk(clk_b), .rst_n, .d(yc), .q(z1));
endmodule
