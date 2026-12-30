module top(input logic src_clk, dst_clk, p_i, t_i, u_i, output logic q, u);
    logic p, t;
    always_ff @(posedge src_clk) begin p <= p_i; t <= t_i; end
    always_ff @(posedge src_clk) u <= u_i;
    function automatic logic choose(input logic r, l, z);
        for (logic [4:2] k=0; k<=4; ++k) choose=k[2] ? r : z;
    endfunction
    task automatic receive(input logic r, l, z);
        q <= choose(r, l, z);
    endtask
    always_ff @(posedge dst_clk) receive(p, t, u);
endmodule
