// Test 54: Fixture 21 with its raw clock mux written as a net declaration
// assignment. The flop clock is still a combinational expression.
// Expected: 1 VIOLATION (Ac_cdc05), 0 infos, 1 crossing.

module net_decl_clock_mux (
    input  logic clk_a,
    input  logic clk_b,
    input  logic sel,
    input  logic rst_n,
    input  logic data_in
);

    wire clk_mux = sel ? clk_a : clk_b;

    logic q;
    always_ff @(posedge clk_mux or negedge rst_n) begin
        if (!rst_n)
            q <= 1'b0;
        else
            q <= data_in;
    end

endmodule
