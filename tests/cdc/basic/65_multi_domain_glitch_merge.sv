// Test 65: signals from two asynchronous source domains are ORed into one
// synchronizer (Ac_glitch02). Each source is reported on the shared first
// sync stage.
//
// Expected: 0 violations, 2 CAUTION (Ac_glitch02), 0 info, 2 crossings.
module sync65 (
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

module multi_domain_glitch_merge (
    input  logic clk_a,
    input  logic clk_b,
    input  logic clk_c,
    input  logic rst_n,
    input  logic x,
    input  logic y,
    output logic z
);
    logic xa, yc;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) xa <= 1'b0;
        else        xa <= x;
    always_ff @(posedge clk_c or negedge rst_n)
        if (!rst_n) yc <= 1'b0;
        else        yc <= y;
    sync65 u_s (.clk(clk_b), .rst_n, .d(xa | yc), .q(z));
endmodule
