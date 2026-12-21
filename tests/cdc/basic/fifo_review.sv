module fifo_review (
    input  logic       put_clk, get_clk, local_clear, remote_clear, push,
    input  logic [7:0] payload,
    output logic [7:0] result,
    output logic       ready
);
    logic [7:0] bank [0:7], pipe [0:1];
    logic [1:0] valid;
    logic [3:0] head, tail, put_next, get_next;
    logic [3:0] sent, seen, sent_a, sent_b, seen_a, seen_b;
    wire blocked = sent == (seen_b ^ 4'b1100);
    wire vacant = seen == sent_b;

    always_ff @(posedge put_clk) begin
        seen_a <= seen;
        seen_b <= seen_a;
        if (push && !blocked && !local_clear) begin
            bank[head[2:0]] <= payload;
            put_next = head + 1;
            head <= put_next;
            sent <= put_next ^ (put_next >> 1);
        end
        if (local_clear) begin
            head <= '0;
            sent <= '0;
        end
    end

    always_ff @(posedge get_clk) begin
        sent_a <= sent;
        sent_b <= sent_a;
        pipe[1] <= pipe[0];
        valid[1] <= valid[0];
        valid[0] <= 1'b0;
        pipe[0] <= bank[tail[2:0]];
        if (!vacant && !remote_clear) begin
            valid[0] <= 1'b1;
            get_next = tail + 1;
            tail <= get_next;
            seen <= get_next ^ (get_next >> 1);
        end
        if (remote_clear) begin
            tail <= '0;
            seen <= '0;
        end
    end

    assign result = pipe[1];
    assign ready = valid[1];
endmodule
