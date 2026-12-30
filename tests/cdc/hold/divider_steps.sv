// The first capture is the third edge after reset. A toggle needs five
// parent edges; a driver that stays high cannot supply even the second.
module divider_steps(input logic s, p, rst_n, enable, input logic [1:0] d,
                     output logic [1:0] stage2);
    logic gate, div;
    always_latch if (!s) gate <= enable;
    wire launch = s & gate;
    always_ff @(posedge p or negedge rst_n)
        if (!rst_n) div <= 0;
`ifdef STUCK
        else div <= 1;
`else
        else div <= ~div;
`endif

    logic [1:0] payload, stage1, armed;
    always_ff @(posedge launch or negedge rst_n)
        if (!rst_n) payload <= 0;
        else payload <= payload | d;
`ifdef BYPASS
    wire leaf = p;
`else
    wire leaf = div;
`endif
    always_ff @(posedge leaf or negedge rst_n) begin
        if (!rst_n) begin armed <= 0; stage1 <= 0; stage2 <= 0; end
        else begin
            armed <= armed + 1'b1;
            if (armed == 2) stage1 <= payload;
            stage2 <= stage1;
        end
    end
endmodule
