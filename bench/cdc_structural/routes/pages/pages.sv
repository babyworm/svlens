// The selected record carries independent bits. Only one field reaches the sink.
module top #(parameter int CASE = 0) (
    input logic src_clk, dst_clk, bank_i, kind_i, page_i, sel_i, a_i, b_i, c_i, d_i,
    output logic first_q
);
    logic bank_q, kind_q, page_q, sel_q, a_q, b_q, c_q, d_q;
    always_ff @(posedge src_clk) begin
        bank_q <= bank_i;
        kind_q <= kind_i;
        page_q <= page_i;
        sel_q <= sel_i;
        a_q <= a_i;
        b_q <= b_i;
        c_q <= c_i;
        d_q <= d_i;
    end

    typedef struct packed {logic [1:0] flags; logic erase;} cfg_t;
    typedef struct packed {logic [0:1] flags; logic erase;} ascending_t;
    typedef struct packed {logic spare; cfg_t [1:0] pages;} block_t;
    typedef struct packed {logic spare; cfg_t cfg;} entry_t;
    cfg_t low, high, fixed_cfg;
    cfg_t [1:0][1:0] rows;
    assign low = {c_q, a_q, b_q};
    assign high = {d_q, b_q, a_q};
    assign fixed_cfg = '0;
    assign rows[0] = {high, low};
    assign rows[1] = {low, high};

    logic enable, payload;
    if (CASE == 0) begin : single_index
        cfg_t chosen;
        assign chosen = sel_q ? fixed_cfg : rows[0][bank_q];
        assign enable = 1'b1;
        assign payload = chosen.erase;
    end else if (CASE == 1) begin : double_guard
        cfg_t chosen;
        assign chosen = sel_q ? fixed_cfg : rows[bank_q][kind_q];
        assign enable = chosen.erase;
        assign payload = page_q;
    end else if (CASE == 2) begin : triple_index
        cfg_t [1:0][1:0][1:0] table_i;
        cfg_t chosen;
        assign table_i[0] = rows;
        assign table_i[1] = {rows[0], rows[1]};
        assign chosen = sel_q ? fixed_cfg : table_i[bank_q][kind_q][page_q];
        assign enable = 1'b1;
        assign payload = chosen.erase;
    end else if (CASE == 3) begin : constant_between
        cfg_t [1:0][1:0][1:0] table_i;
        cfg_t chosen;
        assign table_i[0][0] = rows[0];
        assign table_i[1][0] = rows[1];
        assign table_i[0][1] = {kind_q, a_q, c_q, kind_q, b_q, d_q};
        assign table_i[1][1] = table_i[0][1];
        assign chosen = sel_q ? fixed_cfg : table_i[bank_q][1'b0][page_q];
        assign enable = 1'b1;
        assign payload = chosen.erase;
    end else if (CASE == 4) begin : ascending_member
        ascending_t [1:0][1:0] reversed;
        ascending_t chosen;
        assign reversed = rows;
        assign chosen = sel_q ? reversed[bank_q][kind_q] : '0;
        assign enable = 1'b1;
        assign payload = chosen.flags[0];
    end else if (CASE == 5) begin : ascending_array
        cfg_t [0:1][1:0] reversed;
        cfg_t chosen;
        assign reversed[0] = rows[0];
        assign reversed[1] = rows[1];
        assign chosen = sel_q ? reversed[kind_q][bank_q] : fixed_cfg;
        assign enable = 1'b1;
        assign payload = chosen.flags[0];
    end else if (CASE == 6) begin : indexed_member
        block_t [1:0] blocks;
        cfg_t chosen;
        assign blocks[0] = {kind_q, rows[0]};
        assign blocks[1] = {kind_q, rows[1]};
        assign chosen = sel_q ? fixed_cfg : blocks[bank_q].pages[page_q];
        assign enable = 1'b1;
        assign payload = chosen.erase;
    end else if (CASE == 7) begin : nested_guard
        entry_t [1:0][1:0] entries;
        entry_t chosen;
        assign entries[0] = {page_q, high, page_q, low};
        assign entries[1] = {page_q, low, page_q, high};
        assign chosen = sel_q ? entries[bank_q][kind_q] : '0;
        assign enable = chosen.cfg.flags[1];
        assign payload = a_q;
    end

    always_ff @(posedge dst_clk)
        if (enable) first_q <= payload;
endmodule
