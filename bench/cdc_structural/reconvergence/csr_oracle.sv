// Test Boolean support at one address, holding the transfer controls fixed.
module csr_oracle #(parameter integer PAIR = 0, parameter bit MERGE = 0) (
    input logic [11:0] reg_addr,
    input logic a_ack, error_i, err_internal, wr_req, prior,
    output wire depends_a, depends_b, joint, exact
);
    wire [3:0] data;
    for (genvar i = 0; i < 4; i++) begin : cofactors
        csr_pair #(.PAIR(PAIR), .MERGE(MERGE)) mux (
            .reg_addr, .a(i[1]), .b(i[0]), .rdata_i(data[i])
        );
    end
    wire [3:0] captured = !a_ack ? {4{prior}} :
                          (error_i || err_internal || wr_req) ? 4'hf : data;
    assign depends_a = (captured[0] != captured[2]) || (captured[1] != captured[3]);
    assign depends_b = (captured[0] != captured[1]) || (captured[2] != captured[3]);
    assign joint = depends_a && depends_b;

    wire read = a_ack && !error_i && !err_internal && !wr_req;
    wire hit_a = PAIR == 3 ? reg_addr == 12'h000 :
                 PAIR == 2 ? reg_addr == 12'h96c : reg_addr[6:0] == 7'h64;
    wire hit_b = PAIR == 3 ? reg_addr == 12'h010 :
                 PAIR == 2 ? (reg_addr == 12'h56c || reg_addr == 12'h570 ||
                              reg_addr == 12'h7a8) :
                 PAIR == 0 ? reg_addr[6:0] == 7'h78 : reg_addr[6:0] == 7'h68;
    assign exact = (depends_a == (read && hit_a)) &&
                   (depends_b == (read && (hit_b || (MERGE && hit_a))));
endmodule
