module tx_miter (
    input logic [`SHARED_W-1:0] shared,
    input logic [12:0] src_a,
    input logic [12:0] src_b,
    input logic force_strobe,
    output wire diff_byte_strobe,
    output wire diff_data_shift,
    output wire diff_oe,
    output wire diff_oe_shift,
    output wire diff_se0_shift,
    output wire diff_usb_se0,
    output wire diff_any_blocked,
    output wire diff_all_blocked,
    output wire diff_state,
    output wire diff_pkt_start
);
    wire pkt_start_a, pkt_start_b;
    wire strobe_a, strobe_b;
    tx_front front_a (
        .shared(shared),
        .src(src_a),
        .pkt_start(pkt_start_a),
        .bit_strobe(strobe_a)
    );
    tx_front front_b (
        .shared(shared),
        .src(src_b),
        .pkt_start(pkt_start_b),
        .bit_strobe(strobe_b)
    );

    wire eff_strobe_a = strobe_a | force_strobe;
    wire eff_strobe_b = strobe_b | force_strobe;

    wire byte_strobe_a, byte_strobe_b;
    wire [7:0] data_shift_a, data_shift_b;
    wire oe_a, oe_b;
    wire [7:0] oe_shift_a, oe_shift_b;
    wire [7:0] se0_shift_a, se0_shift_b;
    wire usb_se0_a, usb_se0_b;
    wire [2:0] state_a, state_b;

    tx_back back_a (
        .shared(shared),
        .pkt_start(pkt_start_a),
        .bit_strobe(eff_strobe_a),
        .byte_strobe_d(byte_strobe_a),
        .data_shift_d(data_shift_a),
        .oe_d(oe_a),
        .oe_shift_d(oe_shift_a),
        .se0_shift_d(se0_shift_a),
        .usb_se0_d(usb_se0_a),
        .state_d(state_a)
    );
    tx_back back_b (
        .shared(shared),
        .pkt_start(pkt_start_b),
        .bit_strobe(eff_strobe_b),
        .byte_strobe_d(byte_strobe_b),
        .data_shift_d(data_shift_b),
        .oe_d(oe_b),
        .oe_shift_d(oe_shift_b),
        .se0_shift_d(se0_shift_b),
        .usb_se0_d(usb_se0_b),
        .state_d(state_b)
    );

    assign diff_byte_strobe = byte_strobe_a != byte_strobe_b;
    assign diff_data_shift = data_shift_a != data_shift_b;
    assign diff_oe = oe_a != oe_b;
    assign diff_oe_shift = oe_shift_a != oe_shift_b;
    assign diff_se0_shift = se0_shift_a != se0_shift_b;
    assign diff_usb_se0 = usb_se0_a != usb_se0_b;
    assign diff_any_blocked = diff_byte_strobe | diff_data_shift | diff_oe |
                              diff_oe_shift | diff_se0_shift | diff_usb_se0;
    assign diff_all_blocked = diff_byte_strobe & diff_data_shift & diff_oe &
                              diff_oe_shift & diff_se0_shift & diff_usb_se0;
    assign diff_state = state_a != state_b;
    assign diff_pkt_start = pkt_start_a != pkt_start_b;
endmodule
