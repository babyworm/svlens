// Queue one pending word while a four-phase transfer is in flight.
// The acknowledgement bypasses the second stage used for capture.
module split_pipeline(input logic clk_a, clk_b, rst_n, send, d, output logic data_b);
    logic full, buffered, issue, ack_b, ack1, ack2;
    logic [2:0] req;
    logic [1:0] valid, pipe_data;
    logic data_a, r1, r2;
    assign issue = full && !req[0] && !ack2;

    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin
            {ack2, ack1, full, buffered, data_a} <= '0;
            req <= '0;
            valid <= '0;
            pipe_data <= '0;
        end else begin
            {ack2, ack1} <= {ack1, ack_b};
            if (send && !full) buffered <= d;
            if (issue) full <= 0;
            else if (send) full <= 1;
            req <= {req[1:0], issue || (req[0] && !ack2)};
            valid <= {valid[0], issue};
            if (issue) pipe_data[0] <= buffered;
            if (valid[0]) pipe_data[1] <= pipe_data[0];
            if (valid[1]) data_a <= pipe_data[1];
        end

    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) {r1, r2, ack_b, data_b} <= '0;
        else begin
            r1 <= req[2];
            r2 <= r1;
            ack_b <= r1;
            if (r2) data_b <= data_a;
        end
endmodule
