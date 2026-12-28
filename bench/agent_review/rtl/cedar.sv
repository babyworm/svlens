module cedar(
    input logic src, dst, rst_n, offer, input logic [1:0] msg, input logic allow,
    output logic ready, accept, take, output logic [1:0] result
);
    logic req, q1, q2, ack, a1, a2;
    logic [1:0] data_reg;
    assign ready = !(req || a2);
    assign accept = offer && ready;
    assign take = q2 && !ack && allow;
    always_ff @(posedge src) begin
        if (!rst_n) begin
            {req, a1, a2} <= '0;
            data_reg <= '0;
        end else begin
            a1 <= ack;
            a2 <= a1;
            if (a2) req <= 0;
            else if (!req && offer) begin
                req <= 1;
                data_reg <= msg;
            end
        end
    end
    always_ff @(posedge dst) begin
        if (!rst_n) begin
            {q1, q2, ack} <= '0;
            result <= '0;
        end else begin
            q1 <= req;
            q2 <= q1;
            if (!q2) ack <= 0;
            else if (allow) ack <= 1;
            if (take) result <= data_reg;
        end
    end
endmodule
