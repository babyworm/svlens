// Independent, unrelated clocks. Only one lane reaches first_q.
module top #(parameter int CASE = 0) (
    input logic src_clk, dst_clk, sel_i, alt_i, a_i, b_i, c_i, d_i,
    output logic first_q
);
    logic sel_q, alt_q, a_q, b_q, c_q, d_q;
    always_ff @(posedge src_clk) begin
        sel_q <= sel_i;
        alt_q <= alt_i;
        a_q <= a_i;
        b_q <= b_i;
        c_q <= c_i;
        d_q <= d_i;
    end

    typedef struct packed {logic rd, prog, erase;} cfg_t;
    if (CASE == 0) begin : descending
        wire [1:0] word = sel_q ? {c_q, a_q} : {1'b0, b_q};
        always_ff @(posedge dst_clk) first_q <= word[0];
    end else if (CASE == 1) begin : ascending
        wire [0:1] word = sel_q ? {c_q, a_q} : {1'b0, b_q};
        always_ff @(posedge dst_clk) first_q <= word[0];
    end else if (CASE == 2) begin : packed_guard
        cfg_t sw_cfg, hw_cfg, selected;
        assign sw_cfg = {a_q, b_q, c_q};
        assign hw_cfg = '0;
        assign selected = sel_q ? hw_cfg : sw_cfg;
        always_ff @(posedge dst_clk) if (selected.erase) first_q <= d_q;
    end else if (CASE == 3) begin : nested_select
        wire [1:0] word = sel_q ? (alt_q ? {c_q, a_q} : {d_q, b_q}) : {d_q, 1'b0};
        always_ff @(posedge dst_clk) first_q <= word[0];
    end else if (CASE == 4) begin : unused_select
        wire [1:0] word = sel_q ? {alt_q ? a_q : b_q, c_q} : {a_q, d_q};
        always_ff @(posedge dst_clk) first_q <= word[0];
    end else if (CASE == 5) begin : repeated_constant
        wire [3:0] word = sel_q ? {{2{a_q}}, {2{b_q}}} : {c_q, 1'b0, {2{d_q}}};
        always_ff @(posedge dst_clk) first_q <= word[2];
    end else if (CASE == 6) begin : repeated_pair
        wire [0:3] word = sel_q ? {2{a_q, b_q}} : {2{c_q, d_q}};
        always_ff @(posedge dst_clk) first_q <= word[3];
    end else if (CASE == 7) begin : shared_arm
        wire [1:0] word = sel_q ? {a_q, b_q} : {2{a_q}};
        always_ff @(posedge dst_clk) first_q <= word[0];
    end
endmodule
