// SPDX-License-Identifier: MIT
// Times use the two SGDC periods. No testbench process drives the divider Q or leaf.
`timescale 1fs/1fs
module rtl_replay;
    localparam time UsbPeriod = 20833333;
    localparam time IoPeriod = 10416666;
    logic usb_clk = 0, sys_clk = 0, rst_n = 1, sys_run;
    logic [4:0] pins [0:10];
    wire [2:0] stage2;
    integer first_io, io_count, gate;
    integer i;
    wire [4:0] sample = pins[i];
    usb_divider d(.usb_clk, .sys_clk, .usb_reset_n(rst_n), .sys_reset_n(rst_n), .sys_run,
                  .vbus(sample[4]), .bus_reset(sample[3]), .inactive(sample[2]),
                  .active(sample[1]), .sof(sample[0]), .stage2);
    initial begin
        if (!$value$plusargs("FIRST=%d", first_io) || !$value$plusargs("COUNT=%d", io_count) ||
            !$value$plusargs("GATE=%d", gate)) $fatal(1, "Missing parent schedule");
        sys_run = gate[0];
        $readmemb("stimulus.bin", pins);
        $dumpfile("rtl.vcd");
        $dumpvars(0, rtl_replay);
        #1000000 rst_n = 0;
        #7000000 rst_n = 1;
        #232000000;
        $finish;
    end
    initial begin
        i = 0;
        #12000000;
        repeat (11) begin
            usb_clk = 1;
            #(UsbPeriod / 2) usb_clk = 0;
            if (i < 10) i = i + 1;
            #(UsbPeriod - UsbPeriod / 2);
        end
    end
    initial begin
        @(posedge rst_n);
        #(first_io - 8000000);
        repeat (io_count) begin
            sys_clk = 1;
            #(IoPeriod / 2) sys_clk = 0;
            #(IoPeriod / 2);
        end
    end
    always @(rst_n)
        $strobe("R %0d %0d %0d %0d %0d %0d %0d", $time, rst_n, d.cnt, d.clk_int,
                d.u.link_state_q, d.u.stage1, stage2);
    always @(posedge sys_clk)
        $strobe("P %0d %0d %0d %0d", $time, d.cnt, d.clk_int, d.leaf);
    always @(posedge usb_clk)
        $strobe("U %0d %0d %0d %0d %0d %0d", $time, d.u.first_q, d.u.second_q,
                d.u.history_q, d.u.power_q, d.u.link_state_q);
    always @(posedge d.leaf)
        $strobe("D %0d %0d %0d %0d", $time, d.u.link_state_q, d.u.stage1, stage2);
    always @(d.u.link_state_q) if (rst_n) $display("L %0d %0d", $time, d.u.link_state_q);
    always @(d.u.stage1) if (rst_n) $display("A %0d %0d", $time, d.u.stage1);
    always @(stage2) if (rst_n) $display("B %0d %0d", $time, stage2);
endmodule
