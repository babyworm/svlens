// Test 82: Negative pair for Ac_cdc07. Same gray pointer and 2-FF crossing
// as fixture 81, but the pointer wraps by natural overflow (power-of-2
// depth), so no wrap compare guards the load and Ac_cdc07 stays silent.
//
// Expected: 0 violations, 0 cautions, 1 info, 1 crossing.

module neg_ac_cdc07_pow2_fifo (
    input logic wr_clk,
    input logic rd_clk,
    input logic rst_n,
    input logic wr_en
);
    logic [3:0] wr_bin_q, wr_ptr_gray_q;
    wire [3:0] wr_bin_next = wr_bin_q + {3'b0, wr_en};
    wire [3:0] wr_gray_next = (wr_bin_next >> 1) ^ wr_bin_next;

    always_ff @(posedge wr_clk or negedge rst_n)
        if (!rst_n) begin
            wr_bin_q <= '0;
            wr_ptr_gray_q <= '0;
        end else begin
            wr_bin_q <= wr_bin_next;
            wr_ptr_gray_q <= wr_gray_next;
        end

    logic [3:0] sync1, sync2;
    always_ff @(posedge rd_clk or negedge rst_n)
        if (!rst_n) begin
            sync1 <= '0;
            sync2 <= '0;
        end else begin
            sync1 <= wr_ptr_gray_q;
            sync2 <= sync1;
        end
endmodule
