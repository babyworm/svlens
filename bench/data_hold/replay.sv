// Positive edges occur on a 500 ps grid. Time zero in the log is the offer.
module replay;
    bit clk_a, clk_b, rst_n, send, d;
    wire [1:0] accept, take, data_a, data_b, ack;
    for (genvar i = 0; i < 2; i++) begin : twins
        staged #(.Early(i != 0)) dut (
            .clk_a, .clk_b, .rst_n, .send, .ready(1'b1), .d,
            .accept(accept[i]), .take(take[i]), .data_a(data_a[i]),
            .data_b(data_b[i]), .ack(ack[i])
        );
    end

    initial begin
        int pa, pb, phase;
        bit a, b;
        bit [1:0] offered, taken;
        if (!$value$plusargs("period_a_ps=%d", pa) ||
            !$value$plusargs("period_b_ps=%d", pb) ||
            !$value$plusargs("phase_b_ps=%d", phase)) $fatal;
        if (pa <= 0 || pb <= 0 || phase < 0 || phase >= pb ||
            pa % 500 != 0 || pb % 500 != 0 || phase % 500 != 0) $fatal;
        if ($test$plusargs("waves")) begin
            $dumpfile("replay.vcd");
            $dumpvars(0, replay);
        end
        for (int t = -100000; t <= 100000; t += 500) begin
            a = t % pa == 0;
            b = (t - phase) % pb == 0;
            if (a && b) $fatal(1, "Expected strictly ordered edges");
            rst_n = t >= 0;
            send = t == 0;
            d = send;
            #1;
            offered = accept;
            taken = take;
            clk_a = a;
            clk_b = b;
            #1;
            if (rst_n && (a || b))
                for (int i = 0; i < 2; i++)
                    $display("edge %0d %0d %0d %0d %0d %0d %0d %0d %0d", i, t, a,
                             offered[i], d, taken[i], data_a[i], data_b[i], ack[i]);
            clk_a = 0;
            clk_b = 0;
            #498;
        end
        $finish;
    end
endmodule
