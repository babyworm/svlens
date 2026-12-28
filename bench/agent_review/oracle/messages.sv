module messages;
    logic src, dst, rst_n, offer, allow;
    logic [1:0] msg;
    wire ready[3], accept[3], take[3];
    wire [1:0] result[3];
    birch b(src, dst, rst_n, offer, msg, allow, ready[0], accept[0], take[0], result[0]);
    cedar c(src, dst, rst_n, offer, msg, allow, ready[1], accept[1], take[1], result[1]);
    dune  d(src, dst, rst_n, offer, msg, allow, ready[2], accept[2], take[2], result[2]);

    int errors[3], accepted[3], consumed[3];
    bit pending[3], fired[3];
    logic [1:0] expected[3], held[3];
    int period_a, period_b, phase, stall;
    int age_a[3], age_b[3];
    initial begin
        if (!$value$plusargs("a=%d", period_a) || !$value$plusargs("b=%d", period_b)
            || !$value$plusargs("phase=%d", phase) || !$value$plusargs("stall=%d", stall)) $fatal;
        // Source edges are even, destination edges odd. Inputs settle before sampling.
        for (int t = 0; t < 1600; t++) begin
            rst_n = t >= 64;
            offer = rst_n && t < 1400 && (t / 6) % 7 != 3;
            msg = 2'((t / 2) ^ (t / 13));
            allow = stall == 0 || t >= 1400 || ((t / 19) % 4 != 1 && (t / 17) % 5 != 0);
            #1;
            if (t % period_a == 0) begin
                if (rst_n) for (int i = 0; i < 3; i++) begin
                    if (pending[i]) age_a[i]++;
                    if (accept[i] !== (ready[i] && offer)) errors[i]++;
                    if (accept[i]) begin
                        if (pending[i]) errors[i]++;
                        accepted[i]++;
                        expected[i] = msg;
                        pending[i] = 1;
                        age_a[i] = 0;
                        age_b[i] = 0;
                    end
                end
                src = 1;
                #1; src = 0;
            end else #1;
            if (t % period_b == phase) begin
                for (int i = 0; i < 3; i++) begin
                    held[i] = result[i];
                    fired[i] = take[i];
                end
                dst = 1;
                #1; dst = 0;
                if (rst_n) for (int i = 0; i < 3; i++) begin
                    if (pending[i]) age_b[i]++;
                    if (stall == 0 && pending[i] && age_a[i] >= 4 && age_b[i] >= 6 && !fired[i]) errors[i]++;
                    if (fired[i]) begin
                        if (!pending[i] || !allow || result[i] !== expected[i]) errors[i]++;
                        pending[i] = 0;
                        consumed[i]++;
                    end else if (result[i] !== held[i]) errors[i]++;
                end
            end else #1;
        end
        for (int i = 0; i < 3; i++)
            if (!ready[i] || pending[i] || accepted[i] < 4 || accepted[i] != consumed[i]) errors[i]++;
        $display("birch %0d %0d %0d",errors[0],accepted[0],consumed[0]);
        $display("cedar %0d %0d %0d",errors[1],accepted[1],consumed[1]);
        $display("dune %0d %0d %0d",errors[2],accepted[2],consumed[2]);
        $finish;
    end
endmodule
