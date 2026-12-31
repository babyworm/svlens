// The local controls advance every retained bank on each logical step.
// SRAM responses and CSR transactions are applied at the control interface.
module history (
    input wire step, rst, csb, reg_we, tx_sram_gnt, tx_sram_rvalid, rx_sram_gnt,
    input wire [79:0] aux,
    output wire [12:0] rx, tx,
    output wire [2:0] rx_st, tx_st, count,
    output wire rx_valid, rx_empty, tx_empty
);
    reg [157:0] state;
    wire [157:0] d, ad, release_n;
    bank dut (
        .state, .rst, .csb, .scan(4'b0101), .scan_rst(1'b1), .aux,
        .reg_we, .reg_addr(13'h28), .reg_wdata(32'h00040000), .reg_error(1'b0),
        .tx_sram_gnt, .tx_sram_rvalid, .rx_sram_gnt, .rx_sram_rvalid(1'b0), .ready(1'b0),
        .d, .ad, .release_n, .rx_valid, .rx_empty, .tx_empty,
        .pin(), .rst_spi_n(), .rst_rxfifo_n(), .rst_txfifo_n(), .sram_rst_n()
    );
    always @(posedge step) state <= (release_n & d) | (~release_n & ad);
    assign rx = state[12:0];
    assign tx = state[25:13];
    assign rx_st = state[28:26];
    assign tx_st = state[31:29];
    assign count = state[50:48];
endmodule
