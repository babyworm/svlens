// Early publishes the request before the staged bit reaches data_a.
module staged #(parameter bit Early = 0) (
    input  logic clk_a, clk_b, rst_n, send, ready, d,
    output logic accept, take, data_a, data_b, ack
);
    logic req, pending, saved;
    logic req_meta, seen, ack_meta, done_a;
    assign accept = send && !pending && req == done_a;
    assign take = ready && seen != ack;

    always_ff @(posedge clk_a) begin
        if (!rst_n) begin
            {ack_meta, done_a} <= '0;
            {req, pending, saved, data_a} <= '0;
        end else begin
            {ack_meta, done_a} <= {ack, ack_meta};
            pending <= accept;
            if (accept) saved <= d;
            if (pending) data_a <= saved;
            if (Early ? accept : pending) req <= ~req;
        end
    end

    always_ff @(posedge clk_b) begin
        if (!rst_n) begin
            {req_meta, seen} <= '0;
            {ack, data_b} <= '0;
        end else begin
            {req_meta, seen} <= {req, req_meta};
            if (take) begin
                ack <= seen;
                data_b <= data_a;
            end
        end
    end
endmodule
