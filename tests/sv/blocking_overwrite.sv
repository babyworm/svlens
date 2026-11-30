typedef struct packed {
    logic [49:0] payload;
    struct packed { logic [6:0] rsp, data; } integrity;
    logic [1:0] flags;
} response_t;

module response_source(output response_t o);
endmodule

module response_sink(input response_t i);
endmodule

module response_check(input logic [13:0] data_i, output logic [6:0] check_o);
    assign check_o = data_i[13:7] ^ data_i[6:0];
endmodule

module regenerate(input response_t i, output response_t o, output response_t snapshot);
    logic [6:0] rsp_check, data_check;
    response_check u_rsp(i.payload[13:0], rsp_check), u_data(i.payload[27:14], data_check);
    always_comb begin
        o = i;
        snapshot = o;
        o.integrity.rsp = rsp_check;
        o.integrity.data = data_check;
    end
endmodule

module blocking_overwrite(input logic choose, input logic [5:0] idx);
    response_t a, b, final_rsp, prior, choice, optional, indexed;
    response_source u_a(a);
    response_source u_b(b);
    regenerate u_regen(a, final_rsp, prior);
    response_sink u_final(final_rsp), u_prior(prior);

    always_comb begin
        choice = a;
        if (choose)
            choice.integrity = b.integrity;
        else
            choice.integrity = '0;
        optional = choice;
        if (choose)
            optional.flags = b.flags;
        choice.integrity.data = '1;
    end
    response_sink u_choice(choice), u_optional(optional);

    always_comb begin
        indexed = a;
        indexed.payload[idx] = 1'b0;
    end
    response_sink u_indexed(indexed);
endmodule

module byte_source(output logic [7:0] o);
endmodule

module byte_sink(input logic [7:0] i);
endmodule

module blocking_order_controls(input logic [1:0] sel);
    logic [7:0] a, b, swapped, branch, snap, arithmetic;
    logic [4:11] asc;
    logic [4096:0] wide;
    logic [7:0] early, later, incomplete;
    byte_source u_a(a), u_b(b);
    always_comb begin
        swapped = a;
        {swapped[3:0], swapped[7:4]} = swapped;
        asc = a;
        asc[5] = b[0];
        arithmetic = a;
        arithmetic[5:2] = a[3:0] ^ b[3:0];
    end
    always_comb begin
        wide[7:0] = a;
        wide = '0;
        early = later;
        later = b;
        incomplete = a;
        case (sel)
            0: incomplete = b;
        endcase
    end
    byte_sink u_wide(wide[7:0]), u_early(early), u_later(later), u_incomplete(incomplete);

    byte_sink u_swap(swapped), u_ascending(asc), u_arithmetic(arithmetic);

    always @* begin
        branch = a;
        case (sel)
            0: begin
                branch = b;
                snap = branch;
            end
            1: begin
                snap = branch;
                branch = b;
            end
            default: begin
                branch = '0;
                snap = branch;
            end
        endcase
        branch[7:4] = '1;
    end
    byte_sink u_case(branch), u_snap(snap);
endmodule
