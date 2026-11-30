typedef struct packed {
    logic [31:0] q;
    logic qe;
} timer_compare_t;

typedef struct packed {
    timer_compare_t compare_upper0_0;
    timer_compare_t compare_lower0_0;
} timer_regs_t;

module timer_regs(output timer_regs_t reg2hw);
    assign reg2hw = '0;
endmodule

module timer_word(input logic [63:0] i);
endmodule

module timer_row(input logic [63:0] mtimecmp [1]);
    timer_word u_word(mtimecmp[0]);
endmodule

module nested_unpacked_pattern;
    timer_regs_t reg2hw;
    timer_regs u_reg(reg2hw);
    logic [63:0] mtimecmp [1][1];
    assign mtimecmp = '{'{{reg2hw.compare_upper0_0.q, reg2hw.compare_lower0_0.q}}};
    timer_row u_core(mtimecmp[1'b0]);
endmodule

module nested_array_limits(input logic [63:0] word_i);
    logic [63:0] big [65][1];
    assign big = '{65{'{{word_i[63:32], word_i[31:0]}}}};

    typedef logic [7:0] dynamic_row_t[];
    dynamic_row_t rows[2], selected;
    always_comb selected = rows[word_i[0]];
endmodule

module timer_byte(input logic [7:0] i);
endmodule

module timer_grid(input logic [7:0] grid [3:2][-1:0]);
    timer_byte u_pick(grid[3][0]);
endmodule

module nested_grid_pattern;
    timer_regs_t reg2hw;
    timer_regs u_reg(reg2hw);
    logic [7:0] grid [4:5][9:8];
    assign grid = '{'{reg2hw.compare_upper0_0.q[7:0], reg2hw.compare_lower0_0.q[7:0]},
                    '{reg2hw.compare_upper0_0.q[31:24], reg2hw.compare_lower0_0.q[31:24]}};
    timer_grid u_grid(grid);
endmodule
