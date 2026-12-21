module axis_check #(parameter bit LAST = 1);
    bit s_clk, m_clk, s_valid, m_ready;
    bit s_rst = 1, m_rst = 1;
    logic [7:0] s_data, m_data;
    wire s_ready, m_valid;
    always #5 s_clk = !s_clk;
    always #3 m_clk = !m_clk;

    axis_async_fifo #(.LAST_ENABLE(LAST)) dut (
        .s_clk, .s_rst, .s_axis_tdata(s_data), .s_axis_tvalid(s_valid),
        .s_axis_tready(s_ready), .s_axis_tlast(1'b1), .s_axis_tkeep(1'b1),
        .s_axis_tid('0), .s_axis_tdest('0), .s_axis_tuser('0), .s_pause_req('0),
        .m_clk, .m_rst, .m_axis_tdata(m_data), .m_axis_tvalid(m_valid),
        .m_axis_tready(m_ready), .m_pause_req('0)
    );

    initial #150000 $fatal(1, "TIMEOUT");

    initial begin
        repeat (6) @(negedge s_clk);
        s_rst = 0;
        repeat (3) @(negedge m_clk);
        m_rst = 0;
        repeat (12) @(negedge m_clk);
        if (m_valid) $fatal(1, "SPURIOUS_VALID");

        // The stalled output holds two words in addition to the 4096 RAM entries.
        @(negedge s_clk);
        s_valid = 1;
        for (int i = 0; i < 4098; i++) begin
            if (!s_ready) $fatal(1, "EARLY_FULL");
            s_data = i[7:0];
            @(negedge s_clk);
            if (i == 1 && dut.wr_ptr_gray_reg != 13'd3)
                $fatal(1, "WRITE_ENCODING");
        end
        s_valid = 0;
        if (dut.rd_ptr_reg != 2) $fatal(1, "PREFETCH_COUNT");
        if (s_ready) $fatal(1, "FULL_GUARD");

        @(negedge m_clk);
        m_ready = 1;
        for (int i = 0; i < 4098; i++) begin
            if (!m_valid || m_data != i[7:0]) $fatal(1, "ORDER at %0d", i);
            @(negedge m_clk);
        end
        if (m_valid) $fatal(1, "EXTRA_BEAT");

        // Interrupt a second burst. With LAST disabled no frame flush masks
        // a read incorrectly admitted during the synchronized source reset.
        m_ready = 0;
        repeat (6) @(negedge s_clk);
        s_valid = 1;
        repeat (12) @(negedge s_clk);
        s_valid = 0;
        s_rst = 1;
        m_ready = 1;
        wait (dut.m_rst_sync3_reg);
        @(posedge m_clk);
        @(negedge m_clk);
        if (dut.m_axis_tvalid_pipe_reg[0]) $fatal(1, "RESET_ADMISSION");
        repeat (8) @(negedge s_clk);
        s_rst = 0;
        repeat (10) @(negedge s_clk);
        if (m_valid || !s_ready) $fatal(1, "RESET_RECOVERY");
        s_data = 8'ha5;
        s_valid = 1;
        @(negedge s_clk);
        s_valid = 0;
        while (!m_valid) @(negedge m_clk);
        if (m_data != 8'ha5) $fatal(1, "RECOVERY_DATA");
        $display("PASS beats=4098 recovery=a5");
        $finish;
    end
endmodule
