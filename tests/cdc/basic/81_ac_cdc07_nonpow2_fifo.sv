// Test 81: Positive pair for Ac_cdc07. The gray write pointer wraps by an
// explicit compare against fifo_depth instead of natural overflow, so the
// wrap step changes more than one gray bit (non-power-of-2 depth). The
// pointer crosses as one bus through a 2-FF synchronizer.
//
// Expected: 0 violations, 1 caution (Ac_cdc07), 0 infos, 1 crossing.

module ac_cdc07_nonpow2_fifo (
    input logic wr_clk,
    input logic rd_clk,
    input logic rst_n,
    input logic wr_en,
    input logic [3:0] fifo_depth
);
    logic [3:0] wr_bin_q, wr_ptr_gray_q;
    wire [3:0] wr_bin_next = wr_bin_q + {3'b0, wr_en};
    wire [3:0] wr_gray_next = (wr_bin_next >> 1) ^ wr_bin_next;

    always_ff @(posedge wr_clk or negedge rst_n)
        if (!rst_n) begin
            wr_bin_q <= '0;
            wr_ptr_gray_q <= '0;
        end else if (wr_bin_q == fifo_depth) begin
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
