// SPDX-License-Identifier: MIT
module replay;
    parameter bit ACTIVE = 0, SHARED = 0, THIRD = 0;
    logic s = 0, p = 0, own_aux = 0, reset = !ACTIVE;
    logic [1:0] data = 0;
    wire aux = SHARED ? p : own_aux;
    wire [1:0] stage2;
    clock_controls dut(s, p, aux, reset, 1'b1, 1'b0, data, stage2);

    integer n = 0, arrivals = 0;
    always @(posedge dut.div) arrivals = arrivals + 1;
    initial begin
        $dumpfile("rtl.vcd");
        $dumpvars(0, replay);
        #1 reset = ACTIVE;
        #2 reset = !ACTIVE;
`ifndef TWO
        if (!SHARED) begin
            #2 own_aux = 1;
            #2 own_aux = 0;
        end
`endif
        repeat (9) begin
            n = n + 1;
            #2 p = 1;
            #1 $display("P %0d %b %b %b %b %0d %0d %0d %0d", n, dut.sync1, dut.sync2,
                        dut.ready, dut.div, arrivals, dut.payload, dut.stage1, stage2);
            #1 p = 0;
            // Shared AUX has a falling edge only after the first parent rise.
            if (n == 1 || n == (THIRD ? 5 : 3)) begin
                data = n == 1 ? 1 : 2;
                #2 s = 1;
                #2 s = 0;
            end
        end
    end
endmodule
