// Test 130 (negative): ~(b ^ (b >> 1)) is a one-bit-change code, but
// its code of 0 is 3'b111. Resetting the encoder to 3'b000 (the
// standard gray reset) leaves it off-code; the first update jumps
// 000 -> 110. The proven encoding's own reset correspondence is
// required, so the bus stays Ac_cdc04.
//
// Expected: 0 violations, 1 caution, 0 infos, 1 crossing.

module neg_gray_custom_encoding_reset (
    input logic clk_a, input logic clk_b, input logic rst_n, input logic en,
    output logic [2:0] q
);
    function automatic logic [2:0] enc(input logic [2:0] b);
        return ~(b ^ (b >> 1));
    endfunction
    logic [2:0] bin_q, gray_q, s1_q, s2_q;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) bin_q <= 3'b000; else if (en) bin_q <= bin_q + 3'b001;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) gray_q <= 3'b000; else if (en) gray_q <= enc(bin_q);
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin s1_q <= 3'b000; s2_q <= 3'b000; end
        else begin s1_q <= gray_q; s2_q <= s1_q; end
    assign q = s2_q;
endmodule
