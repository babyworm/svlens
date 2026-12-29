module link_check (
    input wire usb, rst_n, vbus, dp, dn, oe, tick, jjj, sof,
    output wire [2:0] link,
    output wire after8, after9, after10
);
    wire [3:0] pins;
    prim_flop_2sync #(.Width(4)) rx (
        .clk_i(usb), .rst_ni(rst_n), .d_i({dp,dn,1'b1,vbus}), .q_o(pins)
    );
    usbdev_linkstate state (
        .clk_48mhz_i(usb), .rst_ni(rst_n), .us_tick_i(tick),
        .usb_sense_i(pins[0]), .usb_dp_i(pins[3]), .usb_dn_i(pins[2]), .usb_oe_i(oe),
        .rx_jjj_det_i(jjj), .sof_valid_i(sof), .link_state_o(link)
    );
    // The first sample shifts to bit 9 by the tenth USB edge.
    reg [9:0] history;
    always @(posedge usb or negedge rst_n)
        if (!rst_n) history <= 0;
        else history <= {history[8:0], vbus};
    assign after8 = link == 3'b000;
    assign after9 = link == {2'b0,&history[8:3]};
    assign after10 = (|link) == ((&history[9:4]) || (&history[8:3]));
endmodule
