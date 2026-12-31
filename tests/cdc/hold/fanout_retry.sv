// A second synchronizer returns the acknowledgement. A short reset
// leaves the level-sensitive fallback enabled on the receiving side.
module fanout_retry(input logic clk_a, clk_b, rst_n, send, aux, d, output logic data_b);
    logic req_a, r1, r2, ack_b, r1b, r2b, a1, a2, data_a, seen;
    logic warm = 0, ready = 0;
    logic [4:0] age;

    always_ff @(posedge clk_b) begin
        warm <= 1;
        if (!rst_n) ready <= warm;
    end
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) {a2, a1, req_a, data_a} <= '0;
        else begin
            {a2, a1} <= {a1, r2b};
            if (!req_a && !a2 && send) begin
                req_a <= 1;
                data_a <= d;
            end else if (a2) req_a <= 0;
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) {age, seen, r2, ack_b, r1, r2b, r1b, data_b} <= '0;
        else begin
            age <= {age[3:0], 1'b1};
            {r2b, r1b} <= {r1b, req_a};
            {seen, r2, ack_b, r1} <= {r2, r1, r1, req_a};
            if (r2 && (!seen || (!ready && (!ack_b || (!r2b && !age[4])))))
                data_b <= data_a;
        end
endmodule
