// Enumerate all orderings for noncoincident edges at an integer ratio.
module replay #(parameter integer WRITE_EDGE = 6, RATIO = 2);
    logic otp_clk = 0, main_clk = 0, rst_n = 1;
    wire grant, take, sample;
    probe #(.WRITE_EDGE(WRITE_EDGE)) dut (.*);
    integer src_edges, dst_edges, captures, late, mismatch;
    logic offered, dirty, before_write;

    task automatic otp;
        if (grant !== (src_edges == 0)) $fatal(1, "unexpected grant");
        if (grant) offered = dut.payload;
        before_write = dut.payload;
        #1 otp_clk = 1;
        #1 otp_clk = 0;
        if (dut.payload !== (src_edges >= WRITE_EDGE)) $fatal(1, "wrong rewrite edge");
        if (before_write != dut.payload) dirty = 1;
        src_edges = src_edges + 1;
    endtask

    task automatic main;
        if (take !== (dst_edges == 2)) $fatal(1, "wrong capture edge");
        if (take) begin
            captures = captures + 1;
            if (dirty) late = late + 1;
        end
        #1 main_clk = 1;
        #1 main_clk = 0;
        if (dst_edges == 2) begin
            if (sample !== dut.payload) $fatal(1, "wrong sampled value");
            if (sample != offered) mismatch = mismatch + 1;
        end
        dirty = 0;
        dst_edges = dst_edges + 1;
    endtask

    initial begin
        late = 0;
        mismatch = 0;
        for (integer phase = 1; phase <= RATIO; phase = phase + 1) begin
            src_edges = 0;
            dst_edges = 0;
            captures = 0;
            dirty = 0;
            #1 rst_n = 0;
            #1 rst_n = 1;
            if (dut.payload !== 0) $fatal(1, "missing reset");
            repeat (phase) otp();
            main();
            repeat (3) begin
                repeat (RATIO) otp();
                main();
            end
            if (captures != 1) $fatal(1, "missing or repeated capture");
        end
        $display("%0d %0d", late, mismatch);
    end
endmodule
