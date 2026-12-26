// The low bit toggles on every send. Splitting the upper word all the
// way down makes the search follow progressively longer carry periods.
module startup_count(input logic clk_a, clk_b, rst_n, send, output logic [7:0] q);
    logic req, ack, waiting, delayed;
    logic [1:0] sync_a, sync_b;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a) begin
        if (!rst_n) begin
            sync_a <= '0;
            req <= 0;
            waiting <= 0;
            data_a <= '0;
        end else begin
            sync_a <= {sync_a[0], ack};
            if (!waiting && send) begin
                req <= !req;
                waiting <= 1;
                data_a <= data_a + 1'b1;
            end else if (waiting && req == sync_a[1]) waiting <= 0;
        end
    end
    logic seen;
    always_ff @(posedge clk_b) begin
        sync_b <= {sync_b[0], req};
        seen <= sync_b[1];
        delayed <= sync_b[1] != seen;
        if (delayed) begin
            ack <= sync_b[1];
            data_b <= data_a;
        end
    end
    assign q = data_b;
endmodule

// One lane reads pin through logic. Other lanes can see the two
// samplers disagree and must still be checked independently.
module startup_samples(input logic clk_a, clk_b, pin, d0, d1, aux, load, output logic [2:0] data_b);
    logic [2:0] data_a;
    logic a = 0, b = 0, live;
    always_ff @(posedge clk_a) begin
        a <= pin;
        b <= pin;
        live <= live && aux;
        if (live) data_a[0] <= d0;
        if (live || a != b) data_a[2:1] <= {pin, d1};
    end
    always_ff @(posedge clk_b) if (load) data_b <= data_a;
endmodule

// The high bit reads a register with a private synchronous reset.
// Without that reset the low bit could change while live is still high.
module startup_local_reset(input logic clk_a, clk_b, rst_n, d0, d1, aux, load, output logic [2:0] data_b);
    logic [2:0] data_a;
    logic f, live;
    always_ff @(posedge clk_a)
        if (!rst_n) f <= 0;
        else f <= ~f;
    always_ff @(posedge clk_a) begin
        live <= live && aux;
        if (live) data_a <= {f, d1, d0};
    end
    always_ff @(posedge clk_b) if (load) data_b <= data_a;
endmodule

// One high lane observes rst_n as data. Another lane reads a flop
// that uses rst_n as a synchronous reset.
module startup_reset_input(input logic clk_a, clk_b, rst_n, aux, load, d, output logic [2:0] data_b);
    logic [2:0] data_a;
    logic a = 0, f, live;
    always_ff @(posedge clk_a)
        if (!rst_n) f <= 0;
        else f <= ~f;
    always_ff @(posedge clk_a) begin
        a <= 1;
        live <= live && aux;
        if (live) data_a[0] <= d;
        if (live || !rst_n) data_a[2:1] <= {f, a};
    end
    always_ff @(posedge clk_b) if (load) data_b <= data_a;
endmodule
