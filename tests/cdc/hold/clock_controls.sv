// Three independent clocks. The divider starts after a synchronised
// reset release and samples a separate mode register.
module clock_controls(input logic s, p, aux, rst_n, enable, mode,
                      input logic [1:0] d, output logic [1:0] stage2);
`ifdef WIDE
    localparam integer WIDTH = 32;
`else
    localparam integer WIDTH = 2;
`endif
    logic ready, sync1, sync2, div;
    logic [WIDTH-1:0] config_q;
    logic [1:0] payload, stage1;
    always_ff @(posedge p or negedge rst_n) begin
        if (!rst_n) begin sync1 <= 0; sync2 <= 0; end
        else begin sync1 <= 1; sync2 <= sync1; end
    end
    always_ff @(posedge p or negedge sync2)
        if (!sync2) config_q <= 0;
        else config_q <= {config_q[WIDTH-2:0], mode};
    always_ff @(posedge p or negedge sync2)
        if (!sync2) div <= 0;
        else if (config_q == 0) div <= ~div;
`ifdef TWO
    assign ready = 1'b1;
`else
    always_ff @(negedge aux or negedge rst_n)
        if (!rst_n) ready <= 0;
        else ready <= enable;
`endif
    always_ff @(posedge s or negedge rst_n)
        if (!rst_n) payload <= 0;
        else if (ready) payload <= payload | d;
    always_ff @(posedge div or negedge rst_n) begin
        if (!rst_n) begin stage1 <= 0; stage2 <= 0; end
        else begin stage1 <= payload; stage2 <= stage1; end
    end
endmodule
