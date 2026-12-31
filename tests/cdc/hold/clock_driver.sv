// The receiver sees the Q of a different FF through two low-phase clock gates.
// A candidate edge order alone cannot establish that this FF toggled.
module clock_driver(input logic a, b, rst_n, outer, inner, run, input logic [2:0] d, output logic [2:0] q);
    logic [2:0] launch, stage1;
    logic [3:2] div_q;
    logic root_open, leaf_open;

    always_ff @(negedge b or negedge rst_n)
        if (!rst_n) div_q[3] <= 0;
        else
`ifndef RUNNING
            if (run)
`endif
            div_q[3] <= ~div_q[3];

    wire tick = div_q[3];
    always_latch if (!tick) root_open <= outer;
    wire root = tick & root_open;
    always_latch if (!root) leaf_open <= inner;
    wire leaf = root & leaf_open;

    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) launch <= 0;
        else launch <= d;
    always_ff @(posedge leaf or negedge rst_n)
        if (!rst_n) begin stage1 <= 0; q <= 0; end
        else begin stage1 <= launch; q <= stage1; end
endmodule
