// Test 102: Positive pair for fixture 101. Both signals launch from
// clk_a, synchronize separately into clk_c, and join there: the skew
// between the two synchronizers can present a combination that never
// existed in clk_a, so both crossings are Ac_cdc03 CAUTIONs.
//
// Expected: 0 violations, 2 cautions, 0 infos, 2 crossings.

module ac_cdc03_same_launch_domain (
    input  logic clk_a,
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
        if (!rst_n) begin
            data_a <= 1'b0;
            data_b <= 1'b0;
        end else begin
            data_a <= data_a_in;
            data_b <= data_b_in;
        end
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
