// Observe a single valid/ready dependency at each TL-UL boundary.
module slot(input wire active, output wire accepted,
            output wire tlul_pkg::tl_h2d_t tl_d_o,
            input wire tlul_pkg::tl_d2h_t tl_d_i);
    assign tl_d_o = {active, 106'b0};
    assign accepted = tl_d_i.a_ready;
endmodule

module probe(input wire clk_i, rst_ni, input wire [5:0] valid, output wire [5:0] ready);
    for (genvar group = 0; group < 2; ++group) begin : bus
        wire tlul_pkg::tl_h2d_t req [3];
        wire tlul_pkg::tl_d2h_t rsp [3];
        wire tlul_pkg::tl_h2d_t unused;
        for (genvar i = 0; i < 3; ++i) begin : port
            slot src(valid[3*group+i], ready[3*group+i], req[i], rsp[i]);
        end
        // The device is always ready. No host or device buffering.
        tlul_socket_m1 #(
            .M(3), .HReqDepth('0), .HRspDepth('0), .DReqDepth('0), .DRspDepth('0)
        ) arb (
            .clk_i, .rst_ni, .tl_h_i(req), .tl_h_o(rsp), .tl_d_o(unused), .tl_d_i(66'd1)
        );
    end
endmodule
