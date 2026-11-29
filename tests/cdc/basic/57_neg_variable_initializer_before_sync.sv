// Test 57: negative pair for fixture 53. `logic v = expr;` is a variable
// initializer evaluated once at time zero, not a continuous driver, so no
// data path from q_a reaches the synchronizer.
// Expected: 0 violations, 0 infos, 0 crossings.

module neg_variable_initializer_before_sync (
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

    logic glitch_var = q_a & enable;

    always_ff @(posedge clk_b or negedge rst_n) begin
        if (!rst_n) begin
            sync_ff1 <= 1'b0;
            sync_ff2 <= 1'b0;
        end else begin
            sync_ff1 <= glitch_var;
            sync_ff2 <= sync_ff1;
        end
    end

endmodule
