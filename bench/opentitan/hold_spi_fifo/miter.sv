// One update of every extracted bank. An inactive clock leaves its own bank unchanged.
module miter (
    input wire csb, scan_rst, rst, reg_we, reg_error,
    input wire [3:0] scan,
    input wire [12:0] reg_addr,
    input wire [31:0] reg_wdata,
    input wire rx_sram_gnt, rx_sram_rvalid, tx_sram_gnt, tx_sram_rvalid, ready,
    input wire [79:0] aux,
    input wire [157:0] state,
    output wire all_reset, at_reset, retained, pin, rx_valid, rx_empty, tx_empty,
    output wire rst_spi_n, rst_txfifo_n, rst_rxfifo_n, sram_rst_n,
    output wire [157:0] updated,
    output wire [12:0] rx, tx, rx_next, tx_next,
    output wire [15:0] csr_next,
    output wire [2:0] cnt_next
);
    wire [157:0] d, ad, release_n;
    bank dut (.*);
    assign all_reset = ~|release_n;
    assign at_reset = state == ad;
    assign updated = (release_n & d) | (~release_n & ad);
    assign retained = updated == ad;
    assign rx = state[12:0];
    assign tx = state[25:13];
    assign rx_next = updated[12:0];
    assign tx_next = updated[25:13];
    assign csr_next = updated[47:32];
    assign cnt_next = updated[50:48];
endmodule
