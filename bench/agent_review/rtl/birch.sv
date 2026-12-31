module birch(
    input logic src, dst, rst_n, offer, input logic [1:0] msg, input logic allow,
    output logic ready, accept, take, output logic [1:0] result
);
    logic toggle, receipt, meta, synced, ret0, ret1;
    logic [1:0] payload;
    assign ready = toggle == ret1;
    assign accept = ready && offer;
    assign take = allow && (synced != receipt);
    always_ff @(posedge src) begin
        if (!rst_n) begin
            toggle <= 0;
            payload <= 0;
            {ret1, ret0} <= 0;
        end else begin
            {ret1, ret0} <= {ret0, receipt};
            if (offer) payload <= msg;
            if (accept) toggle <= ~toggle;
        end
    end
    always_ff @(posedge dst) begin
        if (!rst_n) begin
            {synced, meta} <= 0;
            receipt <= 0;
            result <= 0;
        end else begin
            {synced, meta} <= {meta, toggle};
            if (take) begin
                receipt <= synced;
                result <= payload;
            end
        end
    end
endmodule
