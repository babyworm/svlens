// Test 67 (negative for 66): the same two synchronized signals stay
// independent in clk_b, each feeding its own flop. No convergence.
//
// Expected: 0 violations, 0 cautions, 2 INFO, 2 crossings.
module sync67 (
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

module neg_sync_independent (
    input  logic clk_a,
    input  logic clk_b,
    input  logic clk_c,
    input  logic rst_n,
    input  logic x,
    input  logic y,
    output logic zx,
    output logic zy
);
    logic xa, yc, xb, yb;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) xa <= 1'b0;
        else        xa <= x;
    always_ff @(posedge clk_c or negedge rst_n)
        if (!rst_n) yc <= 1'b0;
        else        yc <= y;
    sync67 u_x (.clk(clk_b), .rst_n, .d(xa), .q(xb));
    sync67 u_y (.clk(clk_b), .rst_n, .d(yc), .q(yb));
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin
            zx <= 1'b0;
            zy <= 1'b0;
        end else begin
            zx <= xb;
            zy <= yb;
        end
endmodule
