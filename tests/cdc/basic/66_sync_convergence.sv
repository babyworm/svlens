// Test 66: two signals from different source domains (clk_a, clk_c) are each
// properly 2FF-synchronized into clk_b, then converge in one clk_b flop. The
// relative arrival order is undefined (Ac_conv03).
//
// Expected: 0 violations, 2 CAUTION (Ac_conv03), 0 info, 2 crossings.
module sync66 (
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

module sync_convergence (
    input  logic clk_a,
    input  logic clk_b,
    input  logic clk_c,
    input  logic rst_n,
    input  logic x,
    input  logic y,
    output logic z
);
    logic xa, yc, xb, yb;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) xa <= 1'b0;
        else        xa <= x;
    always_ff @(posedge clk_c or negedge rst_n)
        if (!rst_n) yc <= 1'b0;
        else        yc <= y;
    sync66 u_x (.clk(clk_b), .rst_n, .d(xa), .q(xb));
    sync66 u_y (.clk(clk_b), .rst_n, .d(yc), .q(yb));
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) z <= 1'b0;
        else        z <= xb | yb;
endmodule
