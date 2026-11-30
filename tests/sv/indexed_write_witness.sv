module indexed_write_source(input logic [2:0] i, output wire [2:0] q, input logic [4:7] done);
    assign q = i;
endmodule

module indexed_write_sink(input logic i);
endmodule

module indexed_write_witness(input logic [2:0] payload, size, input logic lane);
    wire [2:0] q, tied_q, open_q;
    wire [2:0] index = {2'b10, lane};
    wire signed [2:0] signed_index = {lane, lane, 1'b0};
    wire [2:0] unsigned_index = signed_index;
    wire data_match = q == size;
    wire tied_match = tied_q == size;
    wire open_match = open_q == size;
    logic [4:7] done, tied_done, open_done;
    logic [1:0] out_of_bounds;
    logic [-2:-1] signed_done, unsigned_done;

    always_comb begin
        done = '0;
        done[index] = data_match;
        done[5] = 1'b0;
        done[3'bx] = !data_match;
        done[8] = !data_match;
    end

    always_comb begin
        out_of_bounds = '0;
        out_of_bounds[index] = data_match;
    end

    always_comb begin
        signed_done = '0;
        signed_done[signed_index] = data_match;
    end

    always_comb begin
        unsigned_done = '0;
        unsigned_done[unsigned_index] = data_match;
    end

    always_comb begin
        tied_done = '0;
        tied_done[index] = tied_match;
    end

    always_comb begin
        open_done = '0;
        open_done[index] = open_match;
    end

    indexed_write_source u_source(.i(payload), .q(q), .done(done));
    indexed_write_source u_tied(.i(3'b0), .q(tied_q), .done(tied_done));
    indexed_write_source u_open(.i(), .q(open_q), .done(open_done));
    indexed_write_sink u_selected(.i(done[4]));
    indexed_write_sink u_overwritten(.i(done[5]));
    indexed_write_sink u_other(.i(done[6]));
    indexed_write_sink u_out_of_bounds(.i(out_of_bounds[0]));
    indexed_write_sink u_negative(.i(signed_done[-2]));
    indexed_write_sink u_unsigned(.i(unsigned_done[-2]));
endmodule
