// A single decoded INTR_TEST write, then no further writes.
module replay;
    logic aon_clk = 0, io_clk = 0, plic_clk = 0;
    logic aon_rst_n = 1, io_rst_n = 1, plic_rst_n = 1;
    logic reg_we = 0, reg_error = 0;
    logic [31:0] data;
    wire [1:0] pending;
    timer_irq dut (
        .aon_clk, .io_clk, .plic_clk, .aon_rst_n, .io_rst_n, .plic_rst_n,
        .reg_we, .reg_error, .data, .addr_hit(10'b1000000000),
        .unlocked(1'b1), .sleep(1'b0), .escalation(12'h555),
        .edge_mode(2'b11), .claim(2'b00), .complete(2'b00), .pending
    );

    task automatic aon;
        #1 aon_clk = 1;
        #1 aon_clk = 0;
    endtask
    task automatic sample;
        #1 io_clk = 1;
        #1 io_clk = 0;
        #1 plic_clk = 1;
        #1 plic_clk = 0;
    endtask

    initial begin
        for (integer value = 0; value < 4; value = value + 1) begin
            data = value;
            #1 aon_rst_n = 0; io_rst_n = 0; plic_rst_n = 0;
            #1 aon_rst_n = 1; io_rst_n = 1; plic_rst_n = 1;
            repeat (3) begin
                aon();
                sample();
                if ({dut.state, dut.irq, dut.synced, dut.u_gateway.src_q} !== 0)
                    $fatal(1, "an IRQ changed with writes disabled");
            end

            reg_we = 1;
            reg_error = 1;
            aon();
            if (dut.state !== 0) $fatal(1, "an errored write set interrupt state");
            reg_error = 0;
            aon();
            reg_we = 0;
            if (dut.state !== data[1:0] || dut.irq !== 0) $fatal(1, "wrong test-write edge");
            aon();
            if (dut.irq !== data[1:0]) $fatal(1, "the pending interrupt did not propagate");
            sample();
            if (dut.u_gateway.src_q !== 0) $fatal(1, "missing synchronizer stage");
            sample();
            if (dut.u_gateway.src_q !== data[1:0]) $fatal(1, "wrong PLIC input at lane %0d", value);
        end
        $display("Verified all four INTR_TEST patterns and the rejected-write controls.");
    end
endmodule
