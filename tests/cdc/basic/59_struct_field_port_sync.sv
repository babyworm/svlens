// Test 59: a packed-struct field crosses a module port. The source register
// is a struct in clk_c; the child samples `cfg_i.en` through a 2FF chain in
// clk_b. The crossing must follow the member access through the port, and
// through an output-port struct (`assign reg2hw.en = en_q;`) produced by a
// register-file style child in clk_a.
//
// Expected: 2 INFO (two-FF synchronized), 2 crossings.
typedef struct packed {
    logic       en;
    logic [3:0] val;
} cfg59_t;

module cfg59_regs (
    input  logic   clk,
    input  logic   rst_n,
    input  logic   d,
    output cfg59_t reg2hw
);
    logic en_q;
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) en_q <= 1'b0;
        else        en_q <= d;
    assign reg2hw.en  = en_q;
    assign reg2hw.val = '0;
endmodule

module cfg59_sync (
    input  logic   clk,
    input  logic   rst_n,
    input  cfg59_t cfg_i,
    output logic   q
);
    logic s1;
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            s1 <= 1'b0;
            q  <= 1'b0;
        end else begin
            s1 <= cfg_i.en;
            q  <= s1;
        end
endmodule

module struct_field_port_sync (
    input  logic clk_a,
    input  logic clk_b,
    input  logic clk_c,
    input  logic rst_n,
    input  logic d,
    output logic q0,
    output logic q1
);
    cfg59_t cfg_q;
    always_ff @(posedge clk_c or negedge rst_n)
        if (!rst_n) cfg_q <= '0;
        else        cfg_q.en <= d;

    cfg59_t reg2hw;
    cfg59_regs u_regs (.clk(clk_a), .rst_n, .d, .reg2hw);

    cfg59_sync u_direct (.clk(clk_b), .rst_n, .cfg_i(cfg_q), .q(q0));
    cfg59_sync u_regfile (.clk(clk_b), .rst_n, .cfg_i(reg2hw), .q(q1));
endmodule
