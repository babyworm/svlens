// Test 56: a non-ANSI child drives its output port through a net
// declaration assignment (`output q; wire q = ff_q;`). The parent-side
// wire must still resolve back to the child's FF, so the 2-FF synchronizer
// in clk_b is recognized.
// Expected: 1 INFO (Ac_cdc01, two_ff) on u_src.ff_q -> s1, 1 crossing.

module net_decl_output_src (clk, d, q);
    input clk;
    input d;
    output q;

    logic ff_q;
    always_ff @(posedge clk) ff_q <= d;

    wire q = ff_q;
endmodule

module net_decl_output_port_chase (
    input  logic clk_a,
    input  logic clk_b,
    input  logic d,
    output logic o
);

    wire x;
    net_decl_output_src u_src (.clk(clk_a), .d(d), .q(x));

    logic s1, s2;
    always_ff @(posedge clk_b) begin
        s1 <= x;
        s2 <= s1;
    end

    assign o = s2;

endmodule
