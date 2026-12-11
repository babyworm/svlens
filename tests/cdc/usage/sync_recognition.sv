// Synchronizer recognition from structure, not names
// (tests/test_cdc_cli_usage.sh).

// A binary counter synchronized bit by bit: every bit can change on one
// clock, so each crossing is an Ac_cdc04 wide-bus CAUTION, as when it is
// synchronized as a vector; neither a gray code nor a Johnson counter.
module cnt_bitwise (input logic clk_a, clk_b, output logic [7:0] q);
    logic [7:0] wr_count, s1, s2;
    always_ff @(posedge clk_a) wr_count <= wr_count + 8'd1;
    for (genvar i = 0; i < 8; i++) begin : g_bit
        always_ff @(posedge clk_b) begin s1[i] <= wr_count[i]; s2[i] <= s1[i]; end
    end
    assign q = s2;
endmodule

// A gray-coded FIFO write pointer synchronized bit by bit: INFO async_fifo.
module gray_ptr_bitwise (input logic clk_a, clk_b, rst_n, inc, output logic [3:0] q);
    logic [3:0] wbin, wbin_next, wptr_q, s1, s2;
    assign wbin_next = wbin + inc;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin wbin <= '0; wptr_q <= '0; end
        else begin wbin <= wbin_next; wptr_q <= wbin_next ^ (wbin_next >> 1); end
    for (genvar i = 0; i < 4; i++) begin : g_bit
        always_ff @(posedge clk_b) begin s1[i] <= wptr_q[i]; s2[i] <= s1[i]; end
    end
    assign q = s2;
endmodule
