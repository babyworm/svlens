// Copyright lowRISC contributors.
// SPDX-License-Identifier: Apache-2.0
// Per-lane projection of the OpenTitan register read muxes. See csr_pair.md.
module csr_pair #(parameter integer PAIR = 0, parameter bit MERGE = 0) (
    input logic [11:0] reg_addr,
    input logic a, b,
    output logic rdata_i
);
    // 0 and 1 are ADC, 2 is pinmux, 3 is a USB interrupt vs frame.
    logic [3:0] addr_hit;
    if (PAIR == 2) begin
        assign addr_hit[0] = reg_addr == 12'h96c;
        assign addr_hit[1] = reg_addr == 12'h56c;
        assign addr_hit[2] = reg_addr == 12'h570;
        assign addr_hit[3] = reg_addr == 12'h7a8;
    end else if (PAIR == 3) begin
        assign addr_hit[0] = reg_addr == 12'h000;
        assign addr_hit[1] = reg_addr == 12'h010;
        assign addr_hit[3:2] = '0;
    end else begin
        assign addr_hit[0] = reg_addr[6:0] == 7'h64;
        assign addr_hit[1] = reg_addr[6:0] == (PAIR == 0 ? 7'h78 : 7'h68);
        assign addr_hit[3:2] = '0;
    end
    logic reg_rdata_next;
    always_comb begin
        reg_rdata_next = 1'b0;
        unique case (1'b1)
            addr_hit[0]: reg_rdata_next = MERGE ? a ^ b : a;
            addr_hit[1]: reg_rdata_next = b;
            addr_hit[2]: reg_rdata_next = b;
            addr_hit[3]: reg_rdata_next = b;
            default: reg_rdata_next = 1'b1;
        endcase
    end
    assign rdata_i = reg_rdata_next;
endmodule

module dut #(parameter integer PAIR = 0, parameter bit MERGE = 0) (
    input logic clk_a, clk_b, din_a, din_b,
    input logic [11:0] reg_addr,
    input logic a_ack, error_i, err_internal, wr_req,
    output logic rdata
);
    logic tx_a, tx_b, meta_a, meta_b, sync_a, sync_b;
    always_ff @(posedge clk_a) begin
        tx_a <= din_a;
        tx_b <= din_b;
    end
    always_ff @(posedge clk_b) begin
        meta_a <= tx_a;
        meta_b <= tx_b;
        sync_a <= meta_a;
        sync_b <= meta_b;
    end
    wire rdata_i;
    csr_pair #(.PAIR(PAIR), .MERGE(MERGE)) mux (
        .reg_addr, .a(sync_a), .b(sync_b), .rdata_i
    );
    always_ff @(posedge clk_b) begin
        if (a_ack) rdata <= (error_i || err_internal || wr_req) ? 1'b1 : rdata_i;
    end
endmodule
