// Five rotations of the four-MAIN, one-IO clock schedule.
module replay #(parameter bit COMPLETE = 1, HEALTHY = 1,
                parameter logic [3:0] INIT = 4'b0101);
    logic main_clk = 0, io_clk = 0, rst_n = 1;
    wire [1:0][3:0] copies;
    ack_probe #(.COMPLETE(COMPLETE), .HEALTHY(HEALTHY), .INIT(INIT)) local_ack (.*);
`ifdef PINNED
    wire [1:0][3:0] observed;
    ack_original #(.COMPLETE(COMPLETE), .HEALTHY(HEALTHY)) original (
        .main_clk, .io_clk, .rst_n, .copies(observed)
    );
`endif

    integer elapsed, late_orders;
    logic dirty, late, changed;
    logic [3:0] old, previous;

    task automatic check_pins;
`ifdef PINNED
        if (original.rma_ack_q !== local_ack.rma_ack_q || observed !== copies ||
            original.u_prim_lc_sync_flash_rma_ack.gen_flops.u_prim_flop_2sync.intq !== local_ack.first_q)
            $fatal(1, "Flash ACK or synchronizer differs from the pinned RTL");
`endif
        if (copies[0] !== copies[1]) $fatal(1, "buffered copies disagree");
    endtask

    task automatic source;
        old = local_ack.rma_ack_q;
        #1 main_clk = 1;
        #1 main_clk = 0;
        elapsed = elapsed + 1;
        if (local_ack.rma_ack_q !== ((elapsed >= 2 && COMPLETE && HEALTHY) ? 4'b1010 : 4'b0101))
            $fatal(1, "unexpected ACK at MAIN edge %0d", elapsed);
        if (old != local_ack.rma_ack_q) begin
            dirty = 1;
            changed = 1;
        end
        check_pins();
    endtask

    task automatic receive;
        previous = local_ack.first_q;
        #1 io_clk = 1;
        #1 io_clk = 0;
        if (local_ack.first_q !== local_ack.rma_ack_q || copies[0] !== previous)
            $fatal(1, "wrong sampling order");
        if (dirty) late = 1;
        dirty = 0;
        check_pins();
    endtask

    initial begin
        late_orders = 0;
        changed = 0;
        for (integer phase = 0; phase <= 4; phase = phase + 1) begin
            elapsed = 0;
            dirty = 0;
            late = 0;
            #1 rst_n = 0;
            #1 rst_n = 1;
            if (local_ack.rma_ack_q !== 4'b0101 || local_ack.first_q !== INIT || copies !== {INIT, INIT})
                $fatal(1, "wrong initial value");
            check_pins();
            repeat (phase) source();
            receive();
            repeat (2) begin
                repeat (4) source();
                receive();
            end
            if (late) late_orders = late_orders + 1;
        end
        $display("orders %0d %0d", late_orders, !changed);
    end
endmodule
