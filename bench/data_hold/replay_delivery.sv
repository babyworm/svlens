// Only the active edges matter. The replay file specifies their spacing in ps.
module replay_delivery;
    bit clk_a, clk_b, rst_n, send, ready, d;
    wire accept, take, data_a, data_b, ack;
    staged #(.Early(1'b1)) dut (.*);

    initial begin
        int fd, count, gap;
        bit launch, accepted, taken;
        fd = $fopen("steps.txt", "r");
        if (fd == 0) $fatal;
        if ($fscanf(fd, "%d", count) != 1) $fatal;
        if ($test$plusargs("waves")) begin
            $dumpfile("delivery.vcd");
            $dumpvars(0, replay_delivery);
        end
        repeat (4) begin
            #1;
            clk_a = 1;
            clk_b = 1;
            #1;
            clk_a = 0;
            clk_b = 0;
        end
        rst_n = 1;
        repeat (count) begin
            if ($fscanf(fd, "%d %b %b %b %b", gap, launch, send, ready, d) != 5) $fatal;
            if (gap <= 1) $fatal;
            #(gap - 1);
            accepted = launch && accept;
            taken = !launch && take;
            clk_a = launch;
            clk_b = !launch;
            #1;
            $display("sample %b %b %b %b", accepted, taken, d, data_b);
            clk_a = 0;
            clk_b = 0;
        end
        $fclose(fd);
        $finish;
    end
endmodule
