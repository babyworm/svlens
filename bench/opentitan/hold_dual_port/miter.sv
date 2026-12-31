// The current RAM read words are independent, even for equal addresses.
// Compare read-register D and every physical write strobe.
module miter (
    input [106:0] tl,
    input rst,
    input [`N-1:0] q,
    output [`N-1:0] d,
`ifdef SPI
    input [3:0] scan,
    input [2:0] cnt,
    input csb, scan_rst,
    output spi_n, fifo_n, sram_n, valid,
`else
    input pkt_end,
`endif
    input [`F-1:0] free,
    input [`W-1:0] a_q, b_q, a_data, b_data,
    output [`W-1:0] a_d, b_d,
    output [`E-1:0] a_en, b_en,
    output [`A-1:0] a_addr, b_addr,
    output reg_we, a_req, a_write, b_req, b_write,
    output same, read_ok, write_ok, b_hold
);
    dut u_dut(.*);
    assign same = a_addr == b_addr;
    assign read_ok = (a_d == ((a_req && !a_write) ? a_data : a_q)) &&
                     (b_d == ((b_req && !b_write) ? b_data : b_q));
    assign write_ok = ((|a_en) == (a_req && a_write)) && ((|b_en) == (b_req && b_write));
    assign b_hold = b_d == b_q;
endmodule
