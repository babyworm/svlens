// Each lane has its own request and acknowledgement in a shared FF block.
module packed_fanout(input logic clk_a, clk_b, rst_n, input logic [1:0] send, d, output logic [1:0] data_b);
    logic [1:0] req_a, r1, r2, ack_b, a1, a2, seen, data_a;
    always_ff @(posedge clk_a)
        if (!rst_n) {a2, a1, req_a, data_a} <= '0;
        else begin
            {a2, a1} <= {a1, ack_b};
            for (int i = 0; i < 2; i++) begin
                if (!req_a[i] && !a2[i] && send[i]) begin
                    req_a[i] <= 1;
                    data_a[i] <= d[i];
                end else if (a2[i]) req_a[i] <= 0;
            end
        end
    always_ff @(posedge clk_b)
        if (!rst_n) {seen, r2, ack_b, r1, data_b} <= '0;
        else begin
            {seen, r2, ack_b, r1} <= {r2, r1, r1, req_a};
            if (r2[0] && !seen[0]) data_b[0] <= data_a[0];
            if (r2[1] && !seen[1]) data_b[1] <= data_a[1];
        end
endmodule
