// Test 128 (negative): b ^ (b >> 4) on a 2-bit b is the identity, not
// a gray code: the shift count is self-determined and must not be
// truncated to the 2-bit result width (which would read it as b ^ b).
// The conversion proof must reject it and the bus stays Ac_cdc04.
//
// Expected: 0 violations, 1 caution, 0 infos, 1 crossing.

module neg_gray_shift_count_width (
    input logic clk_a, input logic clk_b, input logic rst_n, input logic en,
    output logic [1:0] q
);
    function automatic logic [1:0] enc(input logic [1:0] b);
        return b ^ (b >> 4);
    endfunction
    logic [1:0] bin_q, gray_q, s1_q, s2_q;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) bin_q <= 2'b00; else if (en) bin_q <= bin_q + 2'b01;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) gray_q <= 2'b00; else if (en) gray_q <= enc(bin_q);
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin s1_q <= 2'b00; s2_q <= 2'b00; end
        else begin s1_q <= gray_q; s2_q <= s1_q; end
    assign q = s2_q;
endmodule
