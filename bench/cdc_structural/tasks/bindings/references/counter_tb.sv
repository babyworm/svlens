module tb;
    logic clk = 0, en = 1;
    wire [2:0] by_ref;
    top dut(.*);
    initial begin
        for (int n = 0; n < 8; ++n) begin
            #1 en = 0;
            #1 if (by_ref !== 0) $fatal(1, "reset failed");
            en = 1;
            repeat (n) begin
                #1 clk = 1;
                #1 clk = 0;
            end
            #1 if (by_ref !== n[2:0]) $fatal(1, "cannot reach state %0d", n);
            clk = 1;
            #1 if (by_ref !== n[2:0] + 3'd1) $fatal(1, "increment from %0d", n);
            clk = 0;
            #1 en = 0;
            #1 if (by_ref !== 0) $fatal(1, "async reset from %0d", n[2:0] + 3'd1);
            clk = 1;
            #1 if (by_ref !== 0) $fatal(1, "reset must override increment");
            clk = 0;
        end
        $display("All eight counter states increment and reset correctly");
        $finish;
    end
endmodule
