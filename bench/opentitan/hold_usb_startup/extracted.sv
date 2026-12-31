// Check the reduced startup transition relations against the independently
// extracted USB D pins. All other pin and register values are unconstrained.
module extracted (
    input wire vbus, dp, dn, pad, override_en, pinflip, diff, tx, rx_reset,
    input wire [1:0] detector, phase_q, idle_q,
    input wire [3:0] io1_q, io2_q,
    input wire [5:0] history_q, ns_q,
    input wire power_q,
    input wire [2:0] link_q, line_q,
    input wire [11:0] symbols_q, timer_q,
    input wire [`FREE_BITS-1:0] free_bits,
    output wire ok
);
    wire [3:0] io1_d, io2_d;
    wire [5:0] history_d;
    wire power_d;
    wire [2:0] link_d;
    wire jjj, tick;
    wire [2:0] line_d;
    wire [1:0] phase_d, idle_d;
    wire [11:0] symbols_d, timer_d;
    wire [5:0] ns_d;
    timing_dut dut (.*);
    assign ok = (override_en || io1_d[0] == vbus) &&
                (io2_d[0] == io1_q[0]) &&
                (history_d == {history_q[4:0], io2_q[0]}) &&
                (power_d == ((&history_d || !(|history_d)) ? io2_q[0] : power_q)) &&
                (link_q != 0 || link_d == {2'b0, power_q}) &&
                (power_q || link_d == 0) &&
                (link_q != 1 || !power_q || link_d == 1 || link_d == 2 || link_d == 5);
endmodule
