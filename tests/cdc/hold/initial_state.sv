// An unreset pending request can launch a capture before the first real send.
module startup(input logic clk_a, clk_b, rst_n, send, d, output logic q);
    logic pending, req_a, ack_b, a1, a2, busy, seen, r1, r2;
    logic data_a, data_b;
    always_ff @(posedge clk_a) begin
        req_a <= pending;
        a1 <= ack_b;
        a2 <= a1;
        seen <= a2;
        if (send && !busy) begin
            data_a <= d;
            pending <= ~pending;
            busy <= 1;
        end else if (a2 != seen) busy <= 0;
    end
    always_ff @(posedge clk_b) begin
        if (!rst_n) begin
            r1 <= 0;
            r2 <= 0;
            ack_b <= 0;
            data_b <= 0;
        end else begin
            r1 <= req_a;
            r2 <= r1;
            ack_b <= r2;
            if (r2 != ack_b) data_b <= data_a;
        end
    end
    assign q = data_b;
endmodule
