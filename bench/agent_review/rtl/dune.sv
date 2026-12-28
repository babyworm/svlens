module dune(
    input logic src, dst, rst_n, offer, input logic [1:0] msg, input logic allow,
    output logic ready, accept, take, output logic [1:0] result
);
    logic armed, token, r0, r1, response, a0, a1;
    logic [1:0] stage, published;
    assign ready = !armed && (a1 == token);
    assign accept = offer && ready;
    assign take = allow && (r1 ^ response);
    always_ff @(posedge src) begin
        if (!rst_n) begin
            {a1, a0, armed, token} <= '0;
            {stage, published} <= '0;
        end else begin
            {a1, a0} <= {a0, response};
            armed <= accept;
            if (accept) stage <= msg;
            if (armed) begin
                published <= msg;
                token <= ~token;
            end
        end
    end
    always_ff @(posedge dst) begin
        if (!rst_n) begin
            {r1, r0, response} <= '0;
            result <= '0;
        end else begin
            {r1, r0} <= {r0, token};
            if (take) begin
                result <= published;
                response <= r1;
            end
        end
    end
endmodule
