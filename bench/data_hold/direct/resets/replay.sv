module replay;
`ifdef HIGH
    localparam bit Asserted = 1;
`else
    localparam bit Asserted = 0;
`endif
    for (genvar m = 0; m < 6; m++) begin : behavior
        for (genvar v = 0; v < 16; v++) begin : reset_word
            logic a = 0, b = 0, rst = !Asserted, allow;
            logic [3:0] d;
            wire [3:0] q;
            reset_copy #(.Reset(v), .Mode(m)) dut (a, b, rst, allow, d, q);
            initial begin
                for (int i = 0; i < 32; i++) begin
                    #1 rst = Asserted;
                    d = i[3:0];
                    allow = i[4];
                    #1 a = 1;
                    #1 a = 0;
                    if (dut.stage1 !== v[3:0] || q !== v[3:0]) $fatal(1);
                    rst = !Asserted;
                    #1 b = 1;
                    #1 b = 0;
                    if (q !== v[3:0]) $fatal(1);
                    $display("%0d %0d %0d %0d", m, v, i, dut.stage1);
                end
            end
        end
    end
endmodule
