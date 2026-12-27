module nextpc(
    input [31:0] addr, addr_i, output_data,
    input [15:0] skid_data_q,
    input ready_i, data_valid, branch_i, skid_valid_q, skid_err_q, output_err,
    output valid_o, enabled, short_step, update_error, changed,
    output [31:0] next_addr, addr_o
);
    // The RTL stores only address bits [31:1].
    wire [30:0] q = addr[31:1];
    wire [30:0] d;
    pc_ff original(.*);
    assign next_addr = {d, 1'b0};
    assign changed = next_addr != addr_o;
    wire accept = ready_i && valid_o;
    wire [31:0] after_fetch = addr_o + (short_step ? 32'd2 : 32'd4);
    wire [31:0] expected = branch_i ? {addr_i[31:1], 1'b0} : accept ? after_fetch : addr_o;
    assign update_error = (addr_o != {q, 1'b0}) || (enabled != (branch_i || accept)) ||
                          (next_addr != expected);
endmodule
