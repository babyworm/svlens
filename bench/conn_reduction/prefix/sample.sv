module sample;
    logic [3:0] d;
    wire [3:0] q[0:7];
    for (genvar m = 0; m < 8; ++m) begin : test
        top #(.MODE(m)) dut(d, q[m]);
    end
    initial for (int i = 0; i < 16; ++i) begin
        d = i[3:0];
        #1;
        for (int m = 0; m < 8; ++m) $display("%0d %0d %0d", m, i, q[m]);
    end
endmodule
