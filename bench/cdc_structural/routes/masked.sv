// A feedback cone drives several receivers, but only some can see it.
module top(
    input logic src_clk, dst_clk, data_i, enable_i, guard_i,
    output logic and_cut_q, or_cut_q, select_cut_q, alias_cut_q,
    output logic exposed_q, conditional_q, both_q
);
    logic data_q, enable_q, guard_q;
    always_ff @(posedge src_clk) begin
        data_q <= data_i;
        enable_q <= enable_i;
        guard_q <= guard_i;
    end
    wire feedback;
    assign feedback = feedback ^ data_q;
    wire alias_d = (feedback & 1'b0) | guard_q;
    always_ff @(posedge dst_clk) begin
        and_cut_q <= guard_q | (feedback & 1'b0);
        or_cut_q <= (1'b1 | feedback) & guard_q;
        select_cut_q <= 1'b0 ? feedback : guard_q;
        alias_cut_q <= alias_d;
        exposed_q <= guard_q | feedback;
        conditional_q <= enable_q ? feedback : guard_q;
        both_q <= alias_d | (feedback & enable_q);
    end
endmodule
