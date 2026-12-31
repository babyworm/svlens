// The valid bit gates two checks on selected fields of a packed request.
package request_pkg;
    typedef struct packed {
        logic kind;
        logic [1:0] check;
        logic reserved;
    } meta_t;
    typedef struct packed {
        logic valid;
        logic [1:0] op;
        logic spare;
        logic [2:0] address;
        logic [1:0] mask;
        meta_t meta;
    } request_t;
    typedef struct packed {
        logic kind;
        logic [2:0] address;
        logic [1:0] op;
        logic [1:0] mask;
    } command_t;

    function automatic command_t fields(request_t req);
        command_t result;
        logic unused;
        unused = ^req;
        result.address = req.address;
        result.op = req.op;
        result.mask = req.mask;
        result.kind = req.meta.kind;
        return result;
    endfunction
endpackage

module producer(input logic [12:0] d, output request_pkg::request_t q);
    assign q = request_pkg::request_t'(d);
endmodule

module parity(input logic [11:0] d_i, output logic [1:0] p_o);
    assign p_o[0] = ^(d_i & 12'h555);
    assign p_o[1] = ^(d_i & 12'haaa);
endmodule

module check_request #(parameter int MODE = 0) (
    input request_pkg::request_t req,
    output logic err_o
);
    import request_pkg::*;
    command_t cmd;
    logic [1:0] p;
    if (MODE == 1 || MODE == 3 || MODE == 8 || MODE == 9) begin : concat_fields
        assign cmd = {req.meta.kind, req.address, req.op, req.mask};
    end else begin : call_fields
        assign cmd = fields(req);
    end
    if (MODE == 2 || MODE == 3) begin : local_checks
        wire [11:0] word = {req.meta.check, 10'(cmd)};
        assign p[0] = ^(word & 12'h555);
        assign p[1] = ^(word & 12'haaa);
    end else if (MODE == 8) begin : alias_checks
        wire [11:0] word = {req.meta.check, 10'(cmd)};
        parity u_p(.d_i(word), .p_o(p));
    end else if (MODE == 9) begin : padded_checks
        parity u_p(.d_i({req.meta.check, 2'b0, cmd}), .p_o(p));
    end else begin : port_checks
        parity u_p(.d_i({req.meta.check, 10'(cmd)}), .p_o(p));
    end
    if (MODE == 4) begin : even
        assign err_o = req.valid & p[0];
    end else if (MODE == 5) begin : odd
        assign err_o = req.valid & p[1];
    end else if (MODE == 6) begin : command_only
        assign err_o = req.valid & ^cmd;
    end else if (MODE == 7) begin : check_only
        assign err_o = req.valid & ^req.meta.check;
    end else begin : both
        assign err_o = req.valid & |p;
    end
endmodule

module sink(input logic d, output logic q);
    assign q = d;
endmodule

module top #(parameter int MODE = 0) (input logic [12:0] bus, output logic result);
    request_pkg::request_t req;
    logic err;
    producer tx(bus, req);
    check_request #(.MODE(MODE)) u_cmd(req, err);
    sink rx(err, result);
endmodule
