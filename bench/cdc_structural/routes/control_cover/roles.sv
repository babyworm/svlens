module top #(parameter int Rows = 32) (
    input logic src_clk, dst_clk, tag_i,
    input logic [2:0] din,
    input logic [12:0] pick,
    output logic covered, joined, mixed, updated, last_wins,
    output logic [1:0] hole, rects);
    logic [2:0] src;
    logic tag;
    always_ff @(posedge src_clk) begin
        src <= din;
        tag <= tag_i;
    end

    wire [127:0] row = {32{{src[2], src[0], src[2], src[1]}}};
    wire [128*Rows:0] bus = {{Rows{row}}, tag};
    wire chosen = bus[pick];
    logic tmp, dead;
    always_comb begin
        tmp = chosen;
        if (&src) tmp = 1'b0;
        dead = chosen;
        dead = (&src) ? 1'b1 : 1'b0;
    end

    always_ff @(posedge dst_clk) begin
        covered <= (&src) ? 1'b0 : (chosen ? 1'b1 : 1'b0);
        joined <= ((&src[2:1]) && src[0]) ? 1'b0 : (chosen ? 1'b1 : 1'b0);
        mixed <= (&src) ? 1'b0 : chosen;
        updated <= tmp;
        last_wins <= dead;
        hole <= {(&src) ? 1'b1 : 1'b0, chosen ? 1'b1 : 1'b0};
        rects <= {(|src) ? 1'b1 : 1'b0, (&src) ? 1'b0 : (chosen ? 1'b1 : 1'b0)};
    end
endmodule
