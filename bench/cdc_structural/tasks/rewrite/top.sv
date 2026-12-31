module top (
    input logic src_clk, dst_clk, p_i, t_i,
    output logic q
);
    logic p, t;
    always_ff @(posedge src_clk) begin
        p <= p_i;
        t <= t_i;
    end

    task automatic mix(input logic r, l);
        logic v;
        v = r; v = v ^ l;
        q <= v;
    endtask

    always_ff @(posedge dst_clk) mix(p, t);
endmodule
