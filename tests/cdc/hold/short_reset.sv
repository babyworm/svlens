// Each domain must see two reset edges before ready goes high. A
// shorter reset allows another write before the receiver's first load.
module short_reset(input logic clk_a, clk_b, rst_n, send, aux, d, output logic data_b);
    logic req_a, r1, r2, ack_b, a1, a2, data_a, seen;
    logic warm = 0, ready = 0, warm_b = 0, ready_b = 0;

    always_ff @(posedge clk_a) begin
        warm <= 1;
        if (!rst_n) ready <= warm;
    end
    always_ff @(posedge clk_b) begin
        warm_b <= 1;
        if (!rst_n) ready_b <= warm_b;
    end
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) {a2, a1, req_a, data_a} <= '0;
        else begin
            {a2, a1} <= {a1, ack_b};
            if (!req_a && !a2 && send) begin
                req_a <= 1;
                data_a <= d;
            end else if (a2) req_a <= 0;
            if (aux && a2 && !ready) data_a <= d;
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) {seen, r2, ack_b, r1, data_b} <= '0;
        else begin
            {seen, r2, ack_b, r1} <= {r2, r1, r1, req_a};
            if (r2 && (!seen || !ready_b)) data_b <= data_a;
        end
endmodule
