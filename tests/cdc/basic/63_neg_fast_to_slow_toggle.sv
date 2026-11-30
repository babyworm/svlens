// Test 63 (negative for 62): the fast-domain event flips a toggle register
// (self-feedback hold), so the synchronized level changes once per event and
// cannot be lost by the slow clock. Same SDC periods as fixture 62.
//
// Expected: 0 violations, 0 cautions, 1 INFO, 1 crossing.
module neg_fast_to_slow_toggle (
    input  logic clk_a,
    input  logic clk_b,
    input  logic rst_n,
    input  logic ev,
    output logic ev_b
);
    logic ta, s1, s2, s2_q;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n)  ta <= 1'b0;
        else if (ev) ta <= ~ta;

    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin
            s1 <= 1'b0;
            s2 <= 1'b0;
        end else begin
            s1 <= ta;
            s2 <= s1;
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) s2_q <= 1'b0;
        else        s2_q <= s2;
    assign ev_b = s2 ^ s2_q;
endmodule
