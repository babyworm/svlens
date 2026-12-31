// SPDX-License-Identifier: MIT
module replay;
    logic s = 0, p = 0, rst_n = 1;
    logic [1:0] d = 0;
    wire [1:0] stage2;
    cycle_driver dut(s, p, rst_n, d, stage2);

    integer n = 0, rises = 0;
`ifdef REASSERT
    wire phase = dut.release_q;
`else
    wire [2:0] phase = dut.phase;
`endif
    // A rise and fall can happen in the same simulator time slot.
    always @(posedge dut.div) rises = rises + 1;

    initial begin
        $dumpfile("rtl.vcd");
        $dumpvars(0, replay);
        #1 rst_n = 0;
        #2 rst_n = 1;
        repeat (10) begin
            #1 $display("P %0d %0d %b %0d %0d %0d %0d",
                        n, phase, dut.div, rises, dut.payload, dut.stage1, stage2);
            #1 p = 0;
            if (n == 0 || n == 3) begin
                d = n == 0 ? 1 : 2;
                #2 s = 1;
                #2 s = 0;
            end
            if (n < 9) #2 p = 1;
            n = n + 1;
        end
    end
endmodule
