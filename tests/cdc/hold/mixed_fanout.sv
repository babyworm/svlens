// The low lane uses the rising pulse. An extra write while acknowledged
// can corrupt the high lane even when both samplers agree.
module mixed_fanout(input logic clk_a, clk_b, send, aux, d, output logic [1:0] data_b = 0);
    logic req_a = 0, r1 = 0, r2 = 0, ack_b = 0, a1 = 0, a2 = 0, seen = 0;
    logic [1:0] data_a = 0;
    always_ff @(posedge clk_a) begin
        {a2, a1} <= {a1, ack_b};
        if (!req_a && !a2 && send) begin
            req_a <= 1;
            data_a <= {d, d};
        end else if (a2) req_a <= 0;
        if (aux && a2) data_a[1] <= d;
    end
    always_ff @(posedge clk_b) begin
        {seen, r2, ack_b, r1} <= {r2, r1, r1, req_a};
        if (r2 && !seen) data_b[0] <= data_a[0];
        if (r2) data_b[1] <= data_a[1];
    end
endmodule
