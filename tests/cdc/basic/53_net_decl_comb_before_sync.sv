// Test 53: Fixture 05 with its glitch logic written as a net declaration
// assignment. `wire w = expr;` is a continuous assignment, so the
// combinational path before the synchronizer must stay visible.
// Expected: 1 CAUTION (Ac_cdc02), 0 violations, 0 infos, 1 crossing.

module net_decl_comb_before_sync (
    input  logic clk_a,
    input  logic clk_b,
    input  logic rst_n,
    input  logic data_in,
    input  logic enable
);

    logic q_a;
    logic sync_ff1, sync_ff2;

    always_ff @(posedge clk_a or negedge rst_n) begin
        if (!rst_n)
            q_a <= 1'b0;
        else
            q_a <= data_in;
    end

    wire glitch_wire = q_a & enable;

    always_ff @(posedge clk_b or negedge rst_n) begin
        if (!rst_n) begin
            sync_ff1 <= 1'b0;
            sync_ff2 <= 1'b0;
        end else begin
            sync_ff1 <= glitch_wire;
            sync_ff2 <= sync_ff1;
        end
    end

endmodule
