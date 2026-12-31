// The low bit of a J sample is zero. Starting in reset, no K sample
// can enter the six-symbol history while both receive paths see J.
module miter (
    input wire rst_ni, usb_dp_i, usb_dn_i, usb_d_i,
    input wire [2:0] line_q, diff_q,
    input wire [11:0] history_q,
    input wire valid_q,
    input wire [3:0] in_ep_q, out_ep_q,
    input wire [10:0] frame_q,
    input wire [`FREE_BITS-1:0] free_bits,
    output wire idle, idle_next, pkt_end_o,
    output wire [3:0] in_ep_next, out_ep_next,
    output wire [10:0] frame_next,
    output wire in_ep_hold, out_ep_hold, frame_hold
);
    wire [2:0] line_d, line_ad, diff_d, diff_ad;
    wire [11:0] history_d, history_ad;
    wire valid_d, valid_ad;
    wire [3:0] in_ep_d, in_ep_ad, out_ep_d, out_ep_ad;
    wire [10:0] frame_d, frame_ad;
    usb_dut dut (.*);

    wire [2:0] line_next = rst_ni ? line_d : line_ad;
    wire [2:0] diff_next = rst_ni ? diff_d : diff_ad;
    wire [11:0] history_next = rst_ni ? history_d : history_ad;
    wire valid_next = rst_ni ? valid_d : valid_ad;
    assign idle = !(line_q[0] || diff_q[0] || |(history_q & 12'h555) || valid_q);
    assign idle_next = !(line_next[0] || diff_next[0] || |(history_next & 12'h555) || valid_next);
    assign in_ep_next = rst_ni ? in_ep_d : in_ep_ad;
    assign out_ep_next = rst_ni ? out_ep_d : out_ep_ad;
    assign frame_next = rst_ni ? frame_d : frame_ad;
    assign in_ep_hold = in_ep_next == in_ep_q;
    assign out_ep_hold = out_ep_next == out_ep_q;
    assign frame_hold = frame_next == frame_q;
endmodule
