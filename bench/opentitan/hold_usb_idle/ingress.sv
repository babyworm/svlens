// Both I/O synchronizer stages start at zero. A high external D+ reaches
// the receiver after two USB edges. The SE0 filter needs six samples.
module ingress (
    input wire cio_dp_i, cio_dn_i, cio_d_i, reg_we,
    input wire [`FREE_BITS-1:0] free_bits,
    input wire [1:0] cfg_q,
    input wire [2:0] first_q, second_q,
    input wire [5:0] se0_q,
    input wire [10:0] guard_q,
    input wire usb_tick, sys_tick, usb_rst_n, sys_rst_n,
    output wire rx_dp, link_reset_o, pkt_end_o,
    output wire safe, safe_next, pinflip_q, pinflip_next, seen_q, seen_next,
    output wire [2:0] first_next, second_next
);
    wire [1:0] cfg_ad, cfg_d;
    wire [2:0] first_ad, first_d, second_ad, second_d;
    wire [5:0] se0_ad, se0_d;
    wire [10:0] guard_ad, guard_d;
    ingress_dut dut (.*);

    wire [1:0] cfg_next = !sys_rst_n ? cfg_ad : sys_tick ? cfg_d : cfg_q;
    assign first_next = !usb_rst_n ? first_ad : usb_tick ? first_d : first_q;
    assign second_next = !usb_rst_n ? second_ad : usb_tick ? second_d : second_q;
    wire [5:0] se0_next = !usb_rst_n ? se0_ad : usb_tick ? se0_d : se0_q;
    wire [10:0] guard_next = !usb_rst_n ? guard_ad : usb_tick ? guard_d : guard_q;
    assign pinflip_q = cfg_q[0];
    assign pinflip_next = cfg_next[0];
    assign seen_q = guard_q[0];
    assign seen_next = guard_next[0];

    // Stages carry {DP, DN, D}. Before DP reaches stage one the history
    // is empty. Before stage two it can contain at most the first sample.
    function automatic invariant(
        input [1:0] cfg,
        input [2:0] first, second,
        input [5:0] se0,
        input [10:0] guards
    );
        invariant = cfg == 0 && guards == 0 && !first[1] && !second[1]
                    && (first[2] || (!second[2] && se0 == 0))
                    && (second[2] || se0[5:1] == 0);
    endfunction
    assign safe = invariant(cfg_q, first_q, second_q, se0_q, guard_q);
    assign safe_next = invariant(cfg_next, first_next, second_next, se0_next, guard_next);
endmodule
