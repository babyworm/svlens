// Functional mode, nominal dividers. Both reset clocks bypass the device gates.
module gates (
    input wire io, usb, por_n, ip_run, parent_req, rst_req, gate_write, reset_write,
    input wire [1:0] gate_data,
    input wire usb_release,
    output wire io4, usb_clk, sys_clk, usb_reset_n, sys_reset_n, src_reset_n
);
    wire por_io, por_usb, io2, por_io2, por_io4;
    prim_flop_2sync #(.Width(1)) io_por (.clk_i(io), .rst_ni(por_n), .d_i(1'b1), .q_o(por_io));
    prim_flop_2sync #(.Width(1)) usb_por (.clk_i(usb), .rst_ni(por_n), .d_i(1'b1), .q_o(por_usb));
    prim_clock_div #(.Divisor(2)) div_2 (
        .clk_i(io), .rst_ni(por_io), .step_down_req_i(1'b0), .step_down_ack_o(),
        .test_en_i(1'b0), .clk_o(io2)
    );
    prim_clock_div #(.Divisor(4)) div_4 (
        .clk_i(io), .rst_ni(por_io), .step_down_req_i(1'b0), .step_down_ack_o(),
        .test_en_i(1'b0), .clk_o(io4)
    );
    prim_flop_2sync #(.Width(1)) io2_por (.clk_i(io2), .rst_ni(por_n), .d_i(1'b1), .q_o(por_io2));
    prim_flop_2sync #(.Width(1)) io4_por (.clk_i(io4), .rst_ni(por_n), .d_i(1'b1), .q_o(por_io4));

    // The two clock enables share a write strobe. The USB reset has its own.
    wire [1:0] en;
    wire release_usb;
    prim_subreg #(.DW(2), .SWACCESS("RW"), .RESVAL(2'b11)) clk_ctrl (
        .clk_i(io4), .rst_ni(por_io4), .we(gate_write), .wd(gate_data),
        .de(1'b0), .d(2'b00), .qe(), .q(en), .qs()
    );
    prim_subreg #(.DW(1), .SWACCESS("RW"), .RESVAL(1'b1)) usb_ctrl (
        .clk_i(io4), .rst_ni(por_io2), .we(reset_write), .wd(usb_release),
        .de(1'b0), .d(1'b0), .qe(), .q(release_usb), .qs()
    );

    wire [1:0] root_en, sw_en, root_clk, peri_clk;
    wire [1:0] raw = {usb, io4}, por = {por_usb, por_io4};
    for (genvar j = 0; j < 2; j++) begin : peri_gate
        prim_clock_gating_sync cg (
            .clk_i(raw[j]), .rst_ni(por[j]), .test_en_i(1'b0),
            .async_en_i(ip_run), .en_o(root_en[j]), .clk_o(root_clk[j])
        );
        prim_flop_2sync #(.Width(1)) sw (
            .clk_i(raw[j]), .rst_ni(por[j]), .d_i(en[j]), .q_o(sw_en[j])
        );
        prim_clock_gating #(.NoFpgaGate(1'b1)) peri (
            .clk_i(root_clk[j]), .en_i(root_en[j] & sw_en[j]),
            .test_en_i(1'b0), .clk_o(peri_clk[j])
        );
    end
    assign {usb_clk, sys_clk} = peri_clk;

    // Parent and system requests are cut at the power manager outputs.
    wire [1:0] parent, src;
    rstmgr_ctrl parent_ctrl (
        .clk_i(io4), .rst_ni(por_io2), .scanmode_i(1'b0), .scan_rst_ni(1'b1),
        .rst_req_i({2{parent_req}}), .rst_parent_ni(2'b11), .rst_no(parent)
    );
    rstmgr_ctrl sys_ctrl (
        .clk_i(io4), .rst_ni(por_io2), .scanmode_i(1'b0), .scan_rst_ni(1'b1),
        .rst_req_i({2{rst_req}}), .rst_parent_ni(parent), .rst_no(src)
    );
    assign src_reset_n = src[1];
    prim_flop_2sync #(.Width(1)) sys_leaf (
        .clk_i(io4), .rst_ni(src[1]), .d_i(1'b1), .q_o(sys_reset_n)
    );
    prim_flop_2sync #(.Width(1)) usb_leaf (
        .clk_i(usb), .rst_ni(src[1]), .d_i(release_usb), .q_o(usb_reset_n)
    );
endmodule
