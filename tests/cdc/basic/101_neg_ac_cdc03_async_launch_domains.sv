// Test 101: Negative pair for Ac_cdc03 (reconvergence). Two signals
// launched from asynchronous domains (clk_a, clk_b) are each properly
// synchronized into clk_c and then join in clk_c logic. Reconvergence
// is the loss of coherence signals had in a common launch domain;
// arrivals from asynchronous launch domains never had coherence to
// lose, so the join is ordinary clk_c logic, not Ac_cdc03. The
// same-launch-domain join remains Ac_cdc03 (see the reconvergence
// unit tests).
//
// Expected: 0 violations, 0 cautions, 2 infos, 2 crossings.

module neg_ac_cdc03_async_launch_domains (
    input  logic clk_a,
    input  logic clk_b,
    input  logic clk_c,
    input  logic rst_n,
    input  logic data_a_in,
    input  logic data_b_in,
    output logic joined_q
);
    logic data_a, data_b;
    logic a_sync_ff1, a_sync_ff2;
    logic b_sync_ff1, b_sync_ff2;

    always_ff @(posedge clk_a or negedge rst_n) begin
        if (!rst_n) data_a <= 1'b0;
        else        data_a <= data_a_in;
    end

    always_ff @(posedge clk_b or negedge rst_n) begin
        if (!rst_n) data_b <= 1'b0;
        else        data_b <= data_b_in;
    end

    always_ff @(posedge clk_c or negedge rst_n) begin
        if (!rst_n) begin
            a_sync_ff1 <= 1'b0;
            a_sync_ff2 <= 1'b0;
            b_sync_ff1 <= 1'b0;
            b_sync_ff2 <= 1'b0;
            joined_q   <= 1'b0;
        end else begin
            a_sync_ff1 <= data_a;
            a_sync_ff2 <= a_sync_ff1;
            b_sync_ff1 <= data_b;
            b_sync_ff2 <= b_sync_ff1;
            joined_q   <= a_sync_ff2 & b_sync_ff2;
        end
    end
endmodule
