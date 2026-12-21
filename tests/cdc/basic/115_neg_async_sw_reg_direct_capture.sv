// Test 115 (negative pair, FP pattern 5): SW register bank captured
// directly, without a synchronizer, in a genuinely asynchronous
// clock domain.  Mirrors top_earlgrey usbdev (u_reg on
// clk_io_div4_peri -> clk_usb_peri, 390 VIOLATIONs: quasi-static
// iso/phy_config bits and configin buffer/size covered only by the
// rdy-bit synchronizer assumption) and spi_device (u_reg ->
// clk_spi_in_buf, 440 VIOLATIONs).  The receiver synchronizers that
// do exist (usbdev_sync_ep_cfg for enable/stall) are recognized
// separately; these direct captures have no synchronizer, handshake
// or FIFO, and the clock pair shares no divider root, so the
// quasi-static / bundled-data assumption alone does not clear them:
// each capture stays VIOLATION and must not become a related-clock
// CAUTION.
//
// Expected: 2 violations, 0 cautions, 0 infos, 2 crossings.

module neg_async_sw_reg_direct_capture (
    input  logic clk_sys_i,
    input  logic rst_sys_ni,
    input  logic clk_usb_i,
    input  logic rst_usb_ni,
    input  logic clk_spi_i,
    input  logic rst_spi_ni,
    input  logic d_i,
    output logic usb_q_o,
    output logic spi_q_o
);
    // SW register bank on the system clock.
    logic reg_q;
    always_ff @(posedge clk_sys_i or negedge rst_sys_ni)
        if (!rst_sys_ni) reg_q <= 1'b0;
        else             reg_q <= d_i;

    // Direct capture in two asynchronous domains, no synchronizer.
    always_ff @(posedge clk_usb_i or negedge rst_usb_ni)
        if (!rst_usb_ni) usb_q_o <= 1'b0;
        else             usb_q_o <= reg_q;
    always_ff @(posedge clk_spi_i or negedge rst_spi_ni)
        if (!rst_spi_ni) spi_q_o <= 1'b0;
        else             spi_q_o <= reg_q;
endmodule
