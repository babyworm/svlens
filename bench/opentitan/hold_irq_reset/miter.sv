// Each column uses its own clock and active-low reset in the original RTL.
// Check the asynchronous load and the enabled edge as separate transitions.
module miter (
    input wire rst_ni,
    input wire [17:0] reg_we,
    input wire [144:0] enable_q, irq_q, state_q,
    input wire [`CSR-1:0] csr,
    output wire [144:0] enable_next, irq_next,
    output wire clear, masked, all_high, timer_next
);
    wire [144:0] enable_ad, enable_d, irq_ad, irq_d, write_lane;
    irq_dut dut (.*);
    assign enable_next = rst_ni ? enable_d : enable_ad;
    assign irq_next = rst_ni ? irq_d : irq_ad;
    assign clear = !(|enable_next) && !(|irq_next);
    assign masked = !(|((enable_next | irq_next) & ~enable_q & ~write_lane));
    assign all_high = &irq_next;
    assign timer_next = enable_next[`TIMER];
endmodule
