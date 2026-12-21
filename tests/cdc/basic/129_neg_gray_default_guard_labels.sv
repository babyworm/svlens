// Test 129 (negative): counter and encoder sit in default arms of
// case statements over the same selector but with different explicit
// labels, so their enables differ (mode 0 advances only the encoder,
// mode 1 only the counter). Equal-looking default guards must not
// prove the gray encoding; the bus stays Ac_cdc04.
//
// Expected: 0 violations, 1 caution, 0 infos, 1 crossing.

module neg_gray_default_guard_labels (
    input logic clk_a, input logic clk_b, input logic rst_n,
    input logic [1:0] mode, output logic [2:0] q
);
    logic [2:0] bin_q, gray_q, s1_q, s2_q;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) bin_q <= 3'b000;
        else case (mode)
            2'd0: begin end
            default: bin_q <= bin_q + 3'b001;
        endcase
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) gray_q <= 3'b000;
        else case (mode)
            2'd1: begin end
            default: gray_q <= bin_q ^ (bin_q >> 1);
        endcase
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin s1_q <= 3'b000; s2_q <= 3'b000; end
        else begin s1_q <= gray_q; s2_q <= s1_q; end
    assign q = s2_q;
endmodule
