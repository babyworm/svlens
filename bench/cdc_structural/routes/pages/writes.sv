// Two banks with noncontiguous array fields. Select the receiving slot separately.
module top #(parameter int FIELD = 0, BANK = 1, PAGE = 1) (
    input logic src_clk, dst_clk, bank_i, page_i, data_i,
    output logic first_q
);
    logic bank_q, page_q, data_q;
    always_ff @(posedge src_clk) begin
        bank_q <= bank_i;
        page_q <= page_i;
        data_q <= data_i;
    end

    typedef struct packed {logic flag, value;} entry_t;
    typedef struct packed {logic spare; entry_t [1:0] pages; logic lock;} block_t;
    block_t [1:0] rows;
    always_comb begin
        rows = '0;
        if (FIELD == 0) rows[bank_q].pages[page_q].value = data_q;
        if (FIELD == 1) rows[bank_q].pages[page_q].flag = data_q;
        if (FIELD == 2) rows[bank_q].lock = data_q;
    end
    always_ff @(posedge dst_clk) first_q <= rows[BANK].pages[PAGE].value;
endmodule
