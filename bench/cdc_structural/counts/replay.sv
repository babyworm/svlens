module replay;
    bit clk_a, clk_b;
    logic [3:0] din;
    logic single_req, no_conflict, both_set, any_set, zeros, pair, blocked, total;
    top dut (.*);

    initial begin
        for (int i = 0; i < 16; i++) begin
            din = i[3:0];
            #1 clk_a = 1;
            #1 clk_a = 0;
            #1 clk_b = 1;
            #1 clk_b = 0;
            $display("sample %0d %b", i, {single_req, no_conflict, both_set, any_set, zeros, pair, blocked, total});
        end
        $finish;
    end
endmodule
