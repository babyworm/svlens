// Test 62: a register updated every cycle of a fast clock (2 ns) is
// synchronized into a slow asynchronous clock (10 ns) through a plain 2FF
// chain. A one-cycle pulse is shorter than a destination cycle and can be
// missed (SDC periods in 62_fast_to_slow_pulse.sdc).
//
// Expected: 0 violations, 1 CAUTION (Ac_cdc01a), 0 info, 1 crossing.
module fast_to_slow_pulse (
    input  logic clk_a,
    input  logic clk_b,
    input  logic rst_n,
    input  logic ev,
    output logic ev_b
);
    logic pa, s1;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) pa <= 1'b0;
        else        pa <= ev;

    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin
            s1   <= 1'b0;
            ev_b <= 1'b0;
        end else begin
            s1   <= pa;
            ev_b <= s1;
        end
endmodule
