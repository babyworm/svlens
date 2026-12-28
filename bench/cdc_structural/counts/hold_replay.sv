// Run each schedule twice. Only the indicated late input bit differs.
module hold_replay;
    bit clk_a, clk_b, rst_n, send, aux;
    logic [7:0] d, q_kind, q_nested, q_raw;
    open_kind kind (.q(q_kind), .o(), .*);
    open_nested_count nested (.q(q_nested), .o(), .*);
    raw_function raw (.q(q_raw), .o(), .*);

    task automatic launch;
        #1 clk_a = 1;
        #1 clk_a = 0;
    endtask

    task automatic sample;
        #1 clk_b = 1;
        #1 clk_b = 0;
    endtask

    task automatic start(input logic [7:0] first);
        rst_n = 0;
        aux = 0;
        send = 0;
        d = first;
        launch();
        sample();
        rst_n = 1;
        send = 1;
        launch();
        send = 0;
        repeat (2) sample();
    endtask

    initial begin
        for (int i = 0; i < 2; i++) begin
            // ABBAB. A zero word selects the auxiliary reload via $onehot0.
            start(0);
            assert (kind.kind == 1 && kind.data_a == 0 && kind.u_rx.take);
            aux = 1;
            d[0] = i[0];
            launch();
            sample();
            assert (q_kind == d);

            // ABBBAAAB. The next transfer changes the clear condition
            // before its request can reach the receiver.
            start(1);
            sample();
            assert (q_nested == 1 && nested.ack);
            repeat (2) launch();
            send = 1;
            d[0] = !i[0];
            launch();
            assert (nested.data == d && nested.u_rx.req_s == nested.ack);
            sample();
            assert (q_nested == {7'b0, i[0]});

            // ABBB. The raw mode pin can invert a stable payload.
            start(8'h0f);
            d[4] = i[0];
            sample();
            assert (raw.data == 8'h0f && q_raw == (i[0] ? 8'h0f : 8'hf0));
        end
        $display("Verified both late-bit values for open_kind, open_nested_count and raw_function.");
        $finish;
    end
endmodule
