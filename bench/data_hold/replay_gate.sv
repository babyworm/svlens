// A rises at 5 ns, B at 9.5 ns. Both gate latches see a low phase first.
module replay_gate;
    bit clk_a, clk_b, rst_n = 1, en_a = 1, send, d;
    wire data_b;
    registered_gate dut (.*);

    always #5000 clk_a = !clk_a;
    initial begin
        #3000;
        forever #6500 clk_b = !clk_b;
    end

    initial begin
        if ($test$plusargs("waves")) begin
            $dumpfile("registered_gate.vcd");
            $dumpvars(0, replay_gate);
        end
        #1 rst_n = 0;
        #3999 rst_n = 1;
        @(negedge clk_a);
        send = 1;
        @(negedge clk_a);
        send = 0;
        repeat (4) @(negedge clk_a);
        send = 1;
        d = 1;
        @(posedge clk_b);
        #1;
        if ($time != 61501 || dut.ce_b != 1 || dut.data_a || data_b) $fatal;
        @(posedge clk_a);
        #1;
        if ($time != 65001 || !dut.data_a || data_b) $fatal;
        @(posedge clk_b);
        #1;
        if ($time != 74501 || !data_b || !dut.ack) $fatal;
        $display("data-hold violation reproduced");
        $finish;
    end
endmodule
