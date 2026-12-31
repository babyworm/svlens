// SPDX-License-Identifier: MIT
// The first launch arms the source. Only the first destination edge loads FF1.
module phase_case (
    input logic p, s, rst_n, go, pass,
    input logic [1:0] data,
    output logic [1:0] q
);
    logic ready, done, div;
    logic [1:0] payload, stage1;
    always_ff @(posedge p or negedge rst_n)
        if (!rst_n) div <= 0;
        else div <= ~div;

    wire root, gated;
    if (`GATES >= 1) begin : first
        logic held;
        always_latch if (!s) held <= go;
        assign root = s & held;
    end else assign root = s;
    if (`GATES >= 2) begin : second
        logic held;
        always_latch if (!root) held <= pass;
        assign gated = root & held;
    end else assign gated = root;

`ifdef SETTLED
    // clk2fflogic reads D before a transition. Delay the formal observation
    // by one step to read D immediately after the parent update.
    logic divided;
    always @($global_clock) divided <= div;
`else
    wire divided = div;
`endif
`ifdef DIV_SOURCE
    wire launch = divided, target = gated;
`else
    wire launch = gated, target = divided;
`endif

    always_ff @(posedge launch or negedge rst_n)
        if (!rst_n) ready <= 0;
        else ready <= 1;
    always_ff @(posedge launch or negedge rst_n)
        if (!rst_n) payload <= 0;
        else if (ready) payload <= payload | data;
    always_ff @(posedge target or negedge rst_n) begin
        if (!rst_n) begin
            done <= 0;
            stage1 <= 0;
            q <= 0;
        end else begin
            done <= 1;
            if (!done) stage1 <= payload;
            q <= stage1;
        end
    end

`ifdef ORACLE
    logic [1:0] boot = 0;
    always @($global_clock) if (boot != 2) boot <= boot + 1;
    always @* begin
        assume (rst_n == (boot == 2));
        assume (go && pass);
        if (boot != 2) assume (!s && !p);
`ifdef SHARED
        assume (s == p);
`ifdef PROVE
        if (boot == 2) assert (stage1 == 0);
`endif
`endif
    end
`endif
endmodule
