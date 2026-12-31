module replay;
    bit clk_a, clk_b;
    logic [3:0] din;
    logic lo_any, hi_any, lo_all, hi_all, lo_odd, hi_odd, blocked, both;
    top dut (.*);

    initial begin
        for (int i = 0; i < 16; i++) begin
            din = i[3:0];
            #1 clk_a = 1;
            #1 clk_a = 0;
            #1 clk_b = 1;
            #1 clk_b = 0;
            $display("sample %0d %b", i, {lo_any, hi_any, lo_all, hi_all, lo_odd, hi_odd, blocked, both});
        end
        $finish;
    end
endmodule
