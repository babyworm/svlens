// Test 131 (negative): signed'(mode) < 1 and unsigned'(mode) < 1
// differ at mode 2 and 3, so counter and encoder enables differ even
// though the casts have the same width. Guard keys must keep the
// conversion signedness; the bus stays Ac_cdc04.
//
// Expected: 0 violations, 1 caution, 0 infos, 1 crossing.

module neg_gray_conversion_signedness_guard (
    input logic clk_a, input logic clk_b, input logic rst_n,
    input logic [1:0] mode, output logic [2:0] q
);
    logic [2:0] bin_q, gray_q, s1_q, s2_q;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) bin_q <= 3'b000;
        else if (signed'(mode) < 1) bin_q <= bin_q + 3'b001;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) gray_q <= 3'b000;
        else if (unsigned'(mode) < 1) gray_q <= bin_q ^ (bin_q >> 1);
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin s1_q <= 3'b000; s2_q <= 3'b000; end
        else begin s1_q <= gray_q; s2_q <= s1_q; end
    assign q = s2_q;
endmodule
