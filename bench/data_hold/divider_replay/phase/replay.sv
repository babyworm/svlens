// SPDX-License-Identifier: MIT
`timescale 1ns/1ps
module replay;
    logic p = 0, s = 0, rst_n = 1;
    wire [1:0] q;
    phase_case dut(.p, .s, .rst_n, .go(1'b1), .pass(1'b1), .data(2'b11), .q);
    integer start_p, start_s;
    initial begin
        if (!$value$plusargs("P=%d", start_p) || !$value$plusargs("S=%d", start_s))
            $fatal(1, "Missing primary clock schedule");
        $dumpfile("rtl.vcd");
        $dumpvars(0, replay);
        fork
            begin #(start_p-5); forever #5 p = ~p; end
            begin #(start_s-5); forever #5 s = ~s; end
            begin
                #1 rst_n = 0;
                #7 rst_n = 1;
                #90;
                $display("final %0d %0d %0d", dut.done, dut.payload, dut.stage1);
                $finish;
            end
        join
    end
    always @(dut.payload) if (rst_n) $display("change %0d %0d", $time, dut.payload);
    always @(posedge dut.target) if (rst_n && !dut.done)
        $display("capture %0d %0d", $time, dut.payload);
endmodule
