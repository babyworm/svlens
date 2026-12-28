// Stop one edge early, then repeat with the complete pulse train.
module replay #(parameter int Wait = 90);
    logic clk_a = 0, clk_b = 0, rst_n;
    wire [1:0] stage2;
    late #(.Wait(Wait)) dut(.*);

    initial begin
        for (int extra = 0; extra < 2; extra++) begin
            rst_n = 1;
            #1 rst_n = 0;
            #1 rst_n = 1;
            for (int step = 1; step <= Wait + extra; step++) begin
                #1 clk_a = 1;
                #1 clk_a = 0;
                if (dut.word_q !== (step <= Wait ? 2'b00 : 2'b11)) $fatal(1, "source at %d", step);
                if (dut.stage1 !== 0 || stage2 !== 0) $fatal(1, "premature receipt");
            end
            #1 clk_b = 1;
            #1 clk_b = 0;
            if (dut.stage1 !== (extra ? 2'b11 : 2'b00) || stage2 !== 0) $fatal(1, "first sample");
        end
        $display("change %0d capture %0d", Wait + 1, Wait + 2);
    end
endmodule
