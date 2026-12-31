// SPDX-License-Identifier: MIT
module cycle_driver(
    input logic s, p, rst_n,
    input logic [1:0] d,
    output logic [1:0] stage2
);
    logic [1:0] payload, stage1;
    logic div;

`ifdef REASSERT
    logic release_q;
    always_ff @(posedge p or negedge rst_n)
        if (!rst_n) release_q <= 0;
        else release_q <= ~release_q;

    // On P2 the divider sees the previous release_q, then clears asynchronously.
    always_ff @(posedge p or negedge release_q)
        if (!release_q) div <= 0;
        else div <= 1;
`else
    logic [2:0] phase;
    always_ff @(posedge p or negedge rst_n)
        if (!rst_n) phase <= 0;
`ifdef PREFIX
        else phase <= phase == 3 ? 1 : phase + 1'b1;
`else
        else phase <= phase == 2 ? 0 : phase + 1'b1;
`endif

    always_ff @(posedge p or negedge rst_n)
        if (!rst_n) div <= 0;
`ifdef LATE
        else if (phase == 2) div <= ~div;
`elsif PREFIX
        else if (phase == 4) div <= ~div;
`elsif ONCE
        else if (phase == 0) div <= 1;
`else
        else if (phase == 3) div <= ~div;
`endif
`endif

    always_ff @(posedge s or negedge rst_n)
        if (!rst_n) payload <= 0;
        else payload <= payload | d;

`ifdef ONCE
    logic armed;
    always_ff @(posedge div or negedge rst_n)
        if (!rst_n) armed <= 0;
        else armed <= 1;
`endif
    always_ff @(posedge div or negedge rst_n)
        if (!rst_n) begin
            stage1 <= 0;
            stage2 <= 0;
        end else begin
`ifdef ONCE
            if (armed) stage1 <= payload;
`else
            stage1 <= payload;
`endif
            stage2 <= stage1;
        end
endmodule
