// Harder cases for the payload hold search (tests/test_cdc_payload_hold.py),
// compiled together with payload_hold.sv. The name gives the expected verdict:
// held_*: proven. run_*: a change can be captured. open_*: not decided.
// raw_*:  the payload is held, but the capture also reads an unsettled signal.
// sgdc_*: the verdict needs a declaration. The test names the verdicts of the others.
// The payload is data_a, its receiver data_b.

// ── Held ────────────────────────────────────────────────────────────────

// The load condition and the loaded value go through functions.
module held_functions (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, ack, ack_s;
    logic [7:0] data_a;
    function automatic logic may_load(logic open, valid);
        if (open) return 1'b0;
        return valid;
    endfunction
    function [7:0] mirror(input [7:0] x);
        integer i;
        for (i = 0; i < 8; i = i + 1) mirror[i] = x[7 - i];
    endfunction
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else if (may_load(req != ack_s, send)) begin req <= ~req; data_a <= mirror(d); end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// A synchronous reset clears the toggles only. The buffer keeps its value and
// the synchronizers settle while the reset lasts.
module held_sync_reset (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic full, busy, req_h, req_a, a1, a2, r1, r2, ack_b;
    logic [7:0] buf_a, data_h, data_a, data_b;
    always_ff @(posedge clk_a)
        if (!rst_n) begin full <= 1'b0; busy <= 1'b0; req_h <= 1'b0; req_a <= 1'b0; end
        else begin
            req_a <= req_h;
            if (full && !busy) begin full <= 1'b0; busy <= 1'b1; req_h <= ~req_h; end
            else begin
                if (send) full <= 1'b1;
                if (req_h == a2) busy <= 1'b0;
            end
        end
    always_ff @(posedge clk_a) begin
        a1 <= ack_b;
        a2 <= a1;
        if (send && !full) buf_a <= d;
        if (full && !busy) data_h <= buf_a;
        data_a <= data_h;
    end
    always_ff @(posedge clk_b) begin
        r1 <= req_a;
        r2 <= r1;
        if (r2 != ack_b) data_b <= data_a;
    end
    always_ff @(posedge clk_b) if (!rst_n) ack_b <= 1'b0; else ack_b <= r2;
    assign q = data_b;
    assign o = aux;
endmodule

// The enable comes straight from a synchronizer without a reset. It starts at
// 0 because the request that it copies has one.
module held_settled_enable (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                            output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) req_a <= 1'b0;
        else if (send && !req_a && !a2) req_a <= 1'b1;
        else if (a2) req_a <= 1'b0;
    always_ff @(posedge clk_a) begin
        a1 <= ack_b;
        a2 <= a1;
        if (send && !req_a && !a2) data_a <= d;
    end
    always_ff @(posedge clk_b) begin
        r1 <= req_a;
        r2 <= r1;
        if (r2) data_b <= data_a;
    end
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) ack_b <= 1'b0; else ack_b <= r2;
    assign q = data_b;
    assign o = aux;
endmodule

// The sender runs on a gated clock, its synchronizer on the free one.
module held_clock_gate (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, ack, ack_s, en_l;
    logic [7:0] data_a;
    always_latch if (!clk_a) en_l = aux;
    wire gclk_a = clk_a & en_l;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge gclk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else if (send && req == ack_s) begin req <= ~req; data_a <= d; end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// The clock gate opens only between transfers, so the clock itself holds data_a.
module held_own_gate (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic req, ack, ack_s, en_l;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_latch if (!clk_a) en_l = send && req == ack_s;
    wire gclk_a = clk_a & en_l;
    always_ff @(posedge gclk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else begin req <= ~req; data_a <= d; end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// Two buffers: the idle one refills while the receiver reads the other.
module held_buffers (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                     output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2, sel, fill, full;
    logic [7:0] data_a, data_h, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin
            {req_a, a1, a2, sel, fill, full} <= '0;
            data_a <= '0;
            data_h <= '0;
        end else begin
            a1 <= ack_b;
            a2 <= a1;
            if (send && !full) begin full <= 1'b1; if (fill) data_h <= d; else data_a <= d; end
            if (full && req_a == a2) begin req_a <= ~req_a; sel <= fill; fill <= ~fill; full <= 1'b0; end
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; if (r2 != ack_b) begin ack_b <= r2; data_b <= sel ? data_h : data_a; end end
    assign q = data_b;
    assign o = aux;
endmodule

// The receiver first decodes a bit of the payload, then captures the rest.
module held_command (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                     output logic [7:0] q, output logic o);
    typedef enum logic [1:0] {IDLE, WRITE, DONE} state_t;
    state_t state;
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack_b; a2 <= a1; if (send && req_a == a2) begin req_a <= ~req_a; data_a <= d; end end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; state <= IDLE; data_b <= '0; end
        else begin
            r1 <= req_a;
            r2 <= r1;
            case (state)
                IDLE: if (r2 != ack_b) state <= data_a[7] ? WRITE : DONE;
                WRITE: begin data_b <= data_a; state <= DONE; end
                default: begin ack_b <= r2; state <= IDLE; end
            endcase
        end
    assign q = data_b;
    assign o = aux;
endmodule

// A synchronous reset that only SGDC identifies.
module sgdc_reset (input logic clk_a, clk_b, wipe, send, aux, input logic [7:0] d,
                   output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a)
        if (wipe) begin req_a <= 1'b0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack_b; a2 <= a1; if (send && req_a == a2) begin req_a <= ~req_a; data_a <= d; end end
    always_ff @(posedge clk_b)
        if (wipe) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; end
        else begin r1 <= req_a; r2 <= r1; if (r2 != ack_b) begin ack_b <= r2; data_b <= data_a; end end
    assign q = data_b;
    assign o = aux;
endmodule

// Each clock has its own reset.
module held_two_resets (input logic clk_a, clk_b, rst_a_n, rst_b_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    hold_tx u_tx (.clk(clk_a), .rst_n(rst_a_n), .valid(send), .ack, .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n(rst_b_n), .req, .data, .ack, .q);
    assign o = aux;
endmodule

// The payload is entry 0 of an array whose other entries belong to the receiver. A loop writes those.
module held_other_entry (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic [7:0] data_a;
    logic [3:0][7:0] data_b;
    always_ff @(posedge clk_a) if (send) data_a <= d;
    assign data_b[0] = data_a;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) data_b[3:1] <= '0; else for (int i = 1; i < 4; i++) data_b[i] <= data_b[i] + 8'(aux);
    assign {q, o} = {data_b[0], ^data_b[3:1]};
endmodule

// One always block per bit, with an AND-OR load.
module held_lanes (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                   output logic [7:0] q, output logic o);
    logic req, ack, ack_s;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    wire load = send & (req ~^ ack_s);
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) req <= 1'b0; else req <= req ^ load;
    for (genvar i = 0; i < 8; i++) begin : g_lane
        always_ff @(posedge clk_a or negedge rst_n)
            if (!rst_n) data_a[i] <= 1'b0; else data_a[i] <= (load & d[i]) | (~load & data_a[i]);
    end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// The request is a bit of the word that holds the payload.
module held_struct (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                    output logic [7:0] q, output logic o);
    typedef struct packed {logic valid; logic [7:0] data;} word_t;
    word_t data_a;
    logic r1, r2, ack_b, a1, a2;
    logic [7:0] data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin
            a1 <= ack_b;
            a2 <= a1;
            if (!data_a.valid && !a2 && send) data_a <= {1'b1, d};
            else if (a2) data_a.valid <= 1'b0;
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= data_a.valid; r2 <= r1; ack_b <= r2; if (r2) data_b <= data_a.data; end
    assign q = data_b;
    assign o = aux;
endmodule

// Each lane has a flop of its own in the array, and only one lane is read.
module held_lane (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                  output logic [7:0] q, output logic o);
    logic req, a1, a2, r1, r2, ack;
    logic [7:0] data_a [2][2], data_b;
    wire load = send && req == a2;
    for (genvar l = 0; l < 2; l++) begin : g_lane
        always_ff @(posedge clk_a)
            if (load) begin data_a[l][0] <= d; for (int i = 1; i < 2; i++) data_a[l][i] <= data_a[l][i-1]; end
    end
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) {req, a2, a1} <= '0; else begin {a2, a1} <= {a1, ack}; req <= req ^ load; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin {ack, r2, r1} <= '0; data_b <= '0; end
        else begin {r2, r1} <= {r1, req}; if (r2 != ack) begin ack <= r2; data_b <= data_a[1][1]; end end
    assign q = data_b;
    assign o = aux;
endmodule

// The word moves through an array whose first entry is the input itself, not a register.
module held_stages (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                    output logic [7:0] q, output logic o);
    logic req, ack, ack_s;
    logic [2:0][7:0] data_a;
    wire load = send && req == ack_s;
    assign data_a[0] = d;
    for (genvar i = 1; i < 3; i++) begin : g_stage
        always_ff @(posedge clk_a) if (load) data_a[i] <= data_a[i - 1];
    end
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) req <= 1'b0; else if (load) req <= ~req;
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a[2]), .ack, .q);
    assign o = aux;
endmodule

// The same with a loop, which could write any entry as far as its index tells.
module held_stage_loop (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, ack, ack_s;
    logic [2:0][7:0] data_a;
    assign data_a[0] = d;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) req <= 1'b0;
        else if (send && req == ack_s) begin
            req <= ~req;
            for (int i = 1; i < 3; i++) data_a[i] <= data_a[i - 1];
        end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a[2]), .ack, .q);
    assign o = aux;
endmodule

// Both synchronizers are shift registers, and two registers read the last bit of each.
module held_vectors (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                     output logic [7:0] q, output logic o);
    logic req, ack;
    logic [1:0] req_sync, ack_sync;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; ack_sync <= '0; data_a <= '0; end
        else begin
            ack_sync <= {ack_sync[0], ack};
            if (send && req == ack_sync[1]) begin req <= ~req; data_a <= d; end
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin req_sync <= '0; ack <= 1'b0; data_b <= '0; end
        else begin
            req_sync <= {req_sync[0], req};
            ack <= req_sync[1];
            if (req_sync[1] != ack) data_b <= data_a;
        end
    assign q = data_b;
    assign o = aux;
endmodule

// The receiver registers the word twice, which looks like a two-flop synchronizer of a bus.
module held_pipeline (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack_b; a2 <= a1; if (send && req_a == a2) begin req_a <= ~req_a; data_a <= d; end end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; q <= '0; end
        else begin
            r1 <= req_a;
            r2 <= r1;
            q <= data_b;
            if (r2 != ack_b) begin ack_b <= r2; data_b <= data_a; end
        end
    assign o = aux;
endmodule

// Each clock synchronizes the release of the reset, and the copies reset all the other flops.
module held_reset_release (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic rst_a_n, rst_b_n, req, ack;
    logic [7:0] data;
    hold_sync2 u_rst_a (.clk(clk_a), .rst_n, .d(1'b1), .q(rst_a_n));
    hold_sync2 u_rst_b (.clk(clk_b), .rst_n, .d(1'b1), .q(rst_b_n));
    hold_tx u_tx (.clk(clk_a), .rst_n(rst_a_n), .valid(send), .ack, .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n(rst_b_n), .req, .data, .ack, .q);
    assign o = aux;
endmodule

// Each clock samples the reset with two flops and uses the second one as a synchronous reset.
module held_reset_samples (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic xa, rst_a_n, xb, rst_b_n, req_a, a1, a2, r1, r2, ack_b;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a) {rst_a_n, xa} <= {xa, rst_n};
    always_ff @(posedge clk_b) {rst_b_n, xb} <= {xb, rst_n};
    always_ff @(posedge clk_a)
        if (!rst_a_n) begin req_a <= 1'b0; a1 <= 1'b0; a2 <= 1'b0; data_a <= '0; end
        else begin a1 <= ack_b; a2 <= a1; if (send && req_a == a2) begin req_a <= ~req_a; data_a <= d; end end
    always_ff @(posedge clk_b)
        if (!rst_b_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; if (r2 != ack_b) begin ack_b <= r2; data_b <= data_a; end end
    assign q = data_b;
    assign o = aux;
endmodule

// All of clk_b, the synchronizer included, works on every fourth edge.
module held_clock_enable (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic [1:0] div;
    logic req, r1, r2, ack_b;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack(ack_b), .d, .req, .data);
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) div <= '0; else div <= div + 2'd1;
    always_ff @(posedge clk_b)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else if (div == '1) begin r1 <= req; r2 <= r1; if (r2 != ack_b) begin ack_b <= r2; data_b <= data; end end
    assign q = data_b;
    assign o = aux;
endmodule

// A test mode takes the reset from another pin.
module held_scan_reset (input logic clk_a, clk_b, rst_n, scan_mode, scan_rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    wire rst_all_n = scan_mode ? scan_rst_n : rst_n;
    hold_tx u_tx (.clk(clk_a), .rst_n(rst_all_n), .valid(send), .ack, .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n(rst_all_n), .req, .data, .ack, .q);
    assign o = aux;
endmodule

// The test mode bypasses the reset synchronizer of each clock with a reset of its own.
module held_scan_bypass (input logic clk_a, clk_b, rst_n, scan_mode, scan_rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic rst_a_n, rst_b_n, req, ack;
    logic [7:0] data;
    hold_sync2 u_rst_a (.clk(clk_a), .rst_n, .d(1'b1), .q(rst_a_n));
    hold_sync2 u_rst_b (.clk(clk_b), .rst_n, .d(1'b1), .q(rst_b_n));
    hold_tx u_tx (.clk(clk_a), .rst_n(scan_mode ? scan_rst_n : rst_a_n), .valid(send), .ack, .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n(scan_mode ? scan_rst_n : rst_b_n), .req, .data, .ack, .q);
    assign o = aux;
endmodule

// The usual reset generator of a chip: a synchronizer that a test mode bypasses.
module hold_rstgen (input logic clk, rst_n, test_mode, output logic q);
    logic [3:0] sync;
    always_ff @(posedge clk or negedge rst_n) if (!rst_n) sync <= '0; else sync <= {sync[2:0], 1'b1};
    assign q = test_mode ? rst_n : sync[3];
endmodule
module held_test_mode (input logic clk_a, clk_b, rst_n, test_mode, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic rst_a_n, rst_b_n, req, ack;
    logic [7:0] data;
    hold_rstgen u_rst_a (.clk(clk_a), .rst_n, .test_mode, .q(rst_a_n));
    hold_rstgen u_rst_b (.clk(clk_b), .rst_n, .test_mode, .q(rst_b_n));
    hold_tx u_tx (.clk(clk_a), .rst_n(rst_a_n), .valid(send), .ack, .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n(rst_b_n), .req, .data, .ack, .q);
    assign o = aux;
endmodule

// aux clears both ends at once and drops the transfer as a whole. Nothing says that it is a reset.
module held_clear_both (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    held_4phase u (.rst_n(rst_n & ~aux), .*);
endmodule

// The toggles rest at 1. The receiver has no reset, but it follows the request while the reset lasts.
module held_high_toggles (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b1; a1 <= 1'b1; a2 <= 1'b1; data_a <= '0; end
        else begin a1 <= ack_b; a2 <= a1; if (send && req_a == a2) begin req_a <= ~req_a; data_a <= d; end end
    always_ff @(posedge clk_b) begin
        r1 <= req_a;
        r2 <= r1;
        if (r2 != ack_b) begin ack_b <= r2; data_b <= data_a; end
    end
    assign q = data_b;
    assign o = aux;
endmodule

// A third clock (aux) sends the word to clk_a, which passes it on. Each bit goes through logic there.
module held_relay (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                   output logic [7:0] q, output logic o);
    logic req_c, ack_c, req_s, ack_a, req, ack_s, req_t, ack_b, flip;
    logic [23:0] data_c, data_a, data_b;
    hold_sync2 u_ack_c (.clk(aux), .rst_n, .d(ack_a), .q(ack_c));
    hold_sync2 u_req_a (.clk(clk_a), .rst_n, .d(req_c), .q(req_s));
    hold_sync2 u_ack_a (.clk(clk_a), .rst_n, .d(ack_b), .q(ack_s));
    hold_sync2 u_req_b (.clk(clk_b), .rst_n, .d(req), .q(req_t));
    always_ff @(posedge aux or negedge rst_n)
        if (!rst_n) begin req_c <= 1'b0; data_c <= '0; end
        else if (req_c == ack_c) begin req_c <= ~req_c; data_c <= {3{d}}; end
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin flip <= 1'b0; ack_a <= 1'b0; req <= 1'b0; data_a <= '0; end
        else begin
            flip <= ~flip;
            if (req_s != ack_a && req == ack_s) begin ack_a <= req_s; req <= ~req; data_a <= data_c ^ {24{flip}}; end
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack_b <= 1'b0; data_b <= '0; end
        else if (req_t != ack_b) begin ack_b <= req_t; data_b <= data_a; end
    assign q = data_b[23:16] ^ data_b[15:8] ^ data_b[7:0];
    assign o = 1'b0;
endmodule

// ── Not held ────────────────────────────────────────────────────────────

// The request toggles without waiting for the acknowledge. Only the word waits.
module run_vectors (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                    output logic [7:0] q, output logic o);
    logic req, ack;
    logic [1:0] req_sync, ack_sync;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; ack_sync <= '0; data_a <= '0; end
        else begin
            ack_sync <= {ack_sync[0], ack};
            if (send) req <= ~req;
            if (send && req == ack_sync[1]) data_a <= d;
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin req_sync <= '0; ack <= 1'b0; data_b <= '0; end
        else begin
            req_sync <= {req_sync[0], req};
            ack <= req_sync[1];
            if (req_sync[1] != ack) data_b <= data_a;
        end
    assign q = data_b;
    assign o = aux;
endmodule

// The receiver of held_pipeline, but the sender does not wait for the acknowledge.
module run_pipeline (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                     output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; end
        else if (send) begin req_a <= ~req_a; data_a <= d; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; q <= '0; end
        else begin
            r1 <= req_a;
            r2 <= r1;
            q <= data_b;
            if (r2 != ack_b) begin ack_b <= r2; data_b <= data_a; end
        end
    assign o = aux;
endmodule

// Another branch reads the payload at any time.
module run_branch (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                   output logic [7:0] q, output logic o);
    logic req, ack, req_s;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (req_s != ack) begin ack <= req_s; data_b <= data; end
        else if (data[7]) data_b <= '0;
    assign q = data_b;
    assign o = aux;
endmodule

// The acknowledge clears the request at once, between two edges of clk_a. The
// next load can come while the receiver still sees the old request.
module run_request_clear (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    wire req_rst_n = rst_n & ~a2;
    always_ff @(posedge clk_a or negedge req_rst_n) if (!req_rst_n) req_a <= 1'b0; else if (send) req_a <= 1'b1;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin a1 <= 1'b0; a2 <= 1'b0; data_a <= '0; end
        else begin a1 <= ack_b; a2 <= a1; if (send && !req_a) data_a <= d; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; if (r2) data_b <= data_a; end
    assign q = data_b;
    assign o = aux;
endmodule

// A pin that is not named like a reset clears the request at any time, next to the reset.
module run_clear_pin (input logic clk_a, clk_b, rst_n, clr_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic req, ack, ack_s;
    logic [7:0] data_a;
    wire req_rst_n = rst_n & clr_n;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge clk_a or negedge req_rst_n) if (!req_rst_n) req <= 1'b0; else if (send && req == ack_s) req <= ~req;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) data_a <= '0; else if (send && req == ack_s) data_a <= d;
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// Such a pin starts a transfer at any time, also while the last one is open.
module run_set_pin (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                    output logic [7:0] q, output logic o);
    logic go, req, ack, ack_s;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge clk_a or posedge aux or negedge rst_n)
        if (!rst_n) go <= 1'b0; else if (aux) go <= 1'b1; else go <= send && !go && req == ack_s;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end else if (go) begin req <= ~req; data_a <= d; end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// The source can load again once the pin, which is active when it is low, has set `again`.
module run_low_set (input logic clk_a, clk_b, rst_n, set_n, send, aux, input logic [7:0] d,
                    output logic [7:0] q, output logic o);
    logic req, ack, again;
    logic [7:0] data_a;
    always_ff @(posedge clk_a or negedge set_n or negedge rst_n)
        if (!rst_n) again <= 1'b0; else if (!set_n) again <= 1'b1; else if (send) again <= 1'b0;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else if (send && again == req) begin req <= ~req; data_a <= d; end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// Only the first edge of clk_a loads and only the third edge of clk_b captures. The pin acts before all of them.
module run_early_pin (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic open, loaded, r2;
    logic [0:1] count;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or posedge aux or negedge rst_n)
        if (!rst_n) open <= 1'b0; else if (aux) open <= 1'b1;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin loaded <= 1'b0; data_a <= '0; end
        else begin loaded <= 1'b1; if (!loaded) data_a <= d; end
    hold_sync2 u_open (.clk(clk_b), .rst_n, .d(open), .q(r2));
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin count <= '0; data_b <= '0; end
        else begin
            if (count != 2'd3) count <= count + 2'd1;
            if (count == 2'd2 && r2) data_b <= data_a;
        end
    assign q = data_b;
    assign o = send;
endmodule

// A pin asks for a transfer and stops the source at once. When it falls, the source goes on, also before the
// receiver has taken the word.
module run_request_pin (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic stop, r1, r2, r3;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or posedge aux or negedge rst_n)
        if (!rst_n) stop <= 1'b0; else if (aux) stop <= 1'b1; else stop <= 1'b0;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) data_a <= '0; else if (!stop) data_a <= d;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) {r3, r2, r1} <= '0; else {r3, r2, r1} <= {r2, r1, aux};
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) data_b <= '0; else if (r2 && !r3) data_b <= data_a;
    assign q = data_b;
    assign o = send;
endmodule

// The clocks are bits of one port.
module run_clock_bits (input logic [1:0] clk, input logic rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    hold_tx_free u_tx (.clk(clk[0]), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx u_rx (.clk(clk[1]), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// A clear pin for the whole receiver. It takes the request again while the sender goes on.
module run_receiver_clear (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n(rst_n & ~aux), .req, .data, .ack, .q);
    assign o = aux;
endmodule

// A second reset frees the sender but leaves the open request alone.
module run_soft_reset (input logic clk_a, clk_b, rst_n, tx_rst, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, ack, ack_s, busy;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else if (send && !busy) begin req <= ~req; data_a <= d; end
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) busy <= 1'b0;
        else if (tx_rst) busy <= 1'b0;
        else if (send) busy <= 1'b1;
        else if (req == ack_s) busy <= 1'b0;
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// The capture and the acknowledge use two synchronizers of one request. The
// second can settle a clock before the first. A simulation without a model of
// metastability never shows it.
module run_two_synchronizers (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                              output logic [7:0] q, output logic o);
    logic req, r2, r3, x2, ack_b;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack(ack_b), .d, .req, .data);
    hold_sync2 u_take (.clk(clk_b), .rst_n, .d(req), .q(r2));
    hold_sync2 u_answer (.clk(clk_b), .rst_n, .d(req), .q(x2));
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r3 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r3 <= r2; ack_b <= x2; if (r2 != r3) data_b <= data; end
    assign q = data_b;
    assign o = aux;
endmodule

// A flush clears the payload without a clock edge.
module run_payload_clear (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic req, ack, ack_s, flush;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; flush <= 1'b0; end
        else begin flush <= aux; if (send && req == ack_s) req <= ~req; end
    always_ff @(posedge clk_a or posedge flush)
        if (flush) data_a <= '0; else if (send && req == ack_s) data_a <= d;
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// One bit of the word has another enable.
module run_one_lane (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                     output logic [7:0] q, output logic o);
    logic req, ack, ack_s;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    wire load = send && req == ack_s;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) req <= 1'b0; else if (load) req <= ~req;
    for (genvar i = 0; i < 8; i++) begin : g_lane
        always_ff @(posedge clk_a or negedge rst_n)
            if (!rst_n) data_a[i] <= 1'b0; else if (i == 5 ? aux : load) data_a[i] <= d[i];
    end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// A second block writes the upper bits one clock after the request leaves.
module run_split_word (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, ack, ack_s, moved;
    logic [5:0] data_h;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    wire load = send && req == ack_s;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; moved <= 1'b0; data_h <= '0; data_a[1:0] <= '0; end
        else begin
            moved <= load;
            if (load) begin req <= ~req; data_h <= d[7:2]; data_a[1:0] <= d[1:0]; end
        end
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) data_a[7:2] <= '0; else if (moved) data_a[7:2] <= data_h;
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// A pin loads the acknowledge synchronizer at any time.
module run_async_load (input logic clk_a, clk_b, rst_n, load, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or posedge load) if (load) {a2, a1} <= {2{aux}}; else {a2, a1} <= {a1, ack_b};
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; end
        else if (send && !req_a && !a2) begin req_a <= 1'b1; data_a <= d; end
        else if (a2) req_a <= 1'b0;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; if (r2) data_b <= data_a; end
    assign q = data_b;
    assign o = ack_b;
endmodule

// The strobe that loads the word depends on a register that is 1 after the reset.
module run_mode (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                 output logic [7:0] q, output logic o);
    logic mode, req, r1, r2, r3;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin mode <= 1'b1; req <= 1'b0; data_a <= '0; end
        else begin
            if (d == 8'h55) mode <= 1'b0;
            if (mode ? aux : send) data_a <= d;
            if (send) req <= ~req;
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; r3 <= 1'b0; data_b <= '0; end
        else begin r1 <= req; r2 <= r1; r3 <= r2; if (r2 != r3) data_b <= data_a; end
    assign q = data_b;
    assign o = mode;
endmodule

// The same with a register that two clocks drive, which can hold any value.
module run_two_events (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic mode, req, r1, r2, r3;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or posedge clk_b) mode <= ~mode;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else begin
            if (mode ? aux : send) data_a <= d;
            if (send) req <= ~req;
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; r3 <= 1'b0; data_b <= '0; end
        else begin r1 <= req; r2 <= r1; r3 <= r2; if (r2 != r3) data_b <= data_a; end
    assign q = data_b;
    assign o = mode;
endmodule

// Two states follow, one for each value of that register, and both load the word again.
module run_any_mode (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                     output logic [7:0] q, output logic o);
    logic mode, req, r1, r2, r3;
    logic [1:0] state;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or posedge clk_b) mode <= ~mode;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; state <= 2'd0; data_a <= '0; end
        else if (state != 2'd0) begin
            data_a <= d;
            if (send) state <= 2'd0;
        end else if (send) begin
            state <= mode ? 2'd3 : 2'd2;
            req <= ~req;
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; r3 <= 1'b0; data_b <= '0; end
        else begin r1 <= req; r2 <= r1; r3 <= r2; if (r2 != r3) data_b <= data_a; end
    assign q = data_b;
    assign o = aux;
endmodule

// The receiver acknowledges on every clock but captures only while enabled.
module run_receiver_enable (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                            output logic [7:0] q, output logic o);
    logic req, r2, ack_b, seen;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack(ack_b), .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(r2));
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) ack_b <= 1'b0; else ack_b <= r2;
    always_ff @(posedge clk_b iff aux or negedge rst_n)
        if (!rst_n) begin seen <= 1'b0; data_b <= '0; end
        else if (r2 != seen) begin seen <= r2; data_b <= data; end
    assign q = data_b;
    assign o = seen;
endmodule

// After a timeout the next word moves up without an acknowledge.
module run_timeout (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                    output logic [7:0] q, output logic o);
    logic req, ack, ack_s, full, late;
    logic [7:0] data_h, data_a;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    wire idle = req == ack_s;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; full <= 1'b0; late <= 1'b0; data_h <= '0; data_a <= '0; end
        else begin
            late <= full && !idle;
            if (!full) begin if (send) begin data_h <= d; full <= 1'b1; end end
            else if (idle || late) begin data_a <= data_h; full <= 1'b0; if (idle) req <= ~req; end
        end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// Of the two words that are captured together, only held_a follows the handshake.
module run_companion (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] held_a, data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; held_a <= '0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin
            a1 <= ack_b;
            a2 <= a1;
            data_a <= {8{aux}};
            if (send && req_a == a2) begin req_a <= ~req_a; held_a <= d; end
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; if (r2 != ack_b) begin ack_b <= r2; data_b <= held_a ^ data_a; end end
    assign q = data_b;
    assign o = aux;
endmodule

// The acknowledge comes from a third clock, which sees the request but not the
// capture. The monitor on clk_b has a variable with the name of its register.
module run_third_clock (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req_a, r1, r2, c1, c2, a1, a2;
    logic [1:0] ack, seen;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack[1]; a2 <= a1; if (send && req_a == a2) begin req_a <= ~req_a; data_a <= d; end end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; if (r1 != r2) data_b <= data_a; end
    always_ff @(posedge aux or negedge rst_n) if (!rst_n) {c2, c1} <= '0; else {c2, c1} <= {c1, req_a};
    if (1) begin : g_ack
        always_ff @(posedge aux or negedge rst_n) if (!rst_n) ack <= '0; else ack <= {c2, c2};
    end
    always_ff @(posedge clk_b) begin : monitor
        logic [1:0] ack;
        ack <= {r2, r1};
        seen <= ack;
    end
    assign q = data_b;
    assign o = ^seen;
endmodule

// The payload changes while the request is on its way, but only in the test mode.
module run_test_mode (input logic clk_a, clk_b, rst_n, test_mode, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic rst_a_n, busy, req, ack, ack_s;
    logic [7:0] data_a;
    hold_rstgen u_rst (.clk(clk_a), .rst_n, .test_mode, .q(rst_a_n));
    hold_sync2 u_sync (.clk(clk_a), .rst_n(rst_a_n), .d(ack), .q(ack_s));
    assign busy = req != ack_s;
    always_ff @(posedge clk_a or negedge rst_a_n)
        if (!rst_a_n) begin req <= 1'b0; data_a <= '0; end
        else begin
            if (send && !busy) req <= ~req;
            if (send && (!busy || test_mode)) data_a <= d;
        end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// Two flops sample one pin, and they can disagree. One of them lets the request go, the other
// one the word. What resets them, a synchronizer, is not logic between the pin and the flops.
module run_two_samplers (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic rst_a_n, x1, x2, sent, loaded, req, ack, ack_s;
    logic [7:0] data_a;
    hold_sync2 u_rst (.clk(clk_a), .rst_n, .d(1'b1), .q(rst_a_n));
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge clk_a or negedge rst_a_n) if (!rst_a_n) x1 <= 1'b0; else x1 <= send;
    always_ff @(posedge clk_a or negedge rst_a_n) if (!rst_a_n) x2 <= 1'b0; else x2 <= send;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin sent <= 1'b0; loaded <= 1'b0; req <= 1'b0; data_a <= '0; end
        else if (sent && loaded) begin if (req == ack_s) begin sent <= 1'b0; loaded <= 1'b0; end end
        else begin
            if (x1 && !sent) begin sent <= 1'b1; req <= ~req; end
            if (x2 && !loaded) begin loaded <= 1'b1; data_a <= d; end
        end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// No reset. A shift register marks the first clocks and sends the first word on its own, even if
// another request has just sent one.
module run_power_up (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                     output logic [7:0] q, output logic o);
    logic [2:0] up = '0;
    logic req = 1'b0, a1 = 1'b0, a2 = 1'b0, r1 = 1'b0, r2 = 1'b0, ack = 1'b0;
    logic [7:0] data_a = '0, data_b = '0;
    always_ff @(posedge clk_a) begin
        up <= {up[1:0], 1'b1};
        {a2, a1} <= {a1, ack};
        if (up[1:0] == 2'b01 || (send && req == a2)) begin req <= ~req; data_a <= d; end
    end
    always_ff @(posedge clk_b) begin
        {r2, r1} <= {r1, req};
        if (r2 != ack) begin ack <= r2; data_b <= data_a; end
    end
    assign q = data_b;
    assign o = aux;
endmodule

// The acknowledge clears the request between two edges of clk_a, at once or through a synchronizer that
// delays only the release. Close to an edge, one bit of the state can see that and the other one not,
// and the sender is idle before the capture.
module hold_clear #(parameter bit SYNC = 0) (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                                             output logic [7:0] q, output logic o);
    typedef enum logic [1:0] {IDLE = 2'b00, SENT = 2'b01, TAKEN = 2'b10, DONE = 2'b11} state_t;
    state_t state;
    logic req, clear, ack, ack_s, req_s, req_q, req_z, done_s;
    logic [1:0] hold;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or posedge ack) if (ack) hold <= '1; else hold <= {hold[0], 1'b0};
    assign clear = SYNC ? hold[1] : ack;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    hold_sync2 u_done (.clk(clk_b), .rst_n, .d(state == DONE), .q(done_s));
    always_ff @(posedge clk_a or posedge clear or negedge rst_n)
        if (!rst_n) req <= 1'b0; else if (clear) req <= 1'b0; else if (state == IDLE && send) req <= 1'b1;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin state <= IDLE; data_a <= '0; end
        else case (state)
            IDLE: if (send) begin state <= SENT; data_a <= d; end
            SENT: if (!req) state <= TAKEN;
            TAKEN: if (ack_s) state <= DONE;
            default: if (!ack_s) state <= IDLE;
        endcase
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin req_q <= 1'b0; req_z <= 1'b0; ack <= 1'b0; data_b <= '0; end
        else begin
            {req_z, req_q} <= {req_q, req_s};
            if (req_s) ack <= 1'b1; else if (done_s) ack <= 1'b0;
            if (req_q && !req_z) data_b <= data_a;
        end
    assign q = data_b;
    assign o = aux;
endmodule
module run_split_state (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    hold_clear u (.*);
endmodule

// The same with a flag for each state. If busy is late to see that the request is gone, both flags
// are set, and the sender starts a transfer during another one.
module run_split_flags (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic idle, busy, req, r1, r2, r3, ack;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or posedge ack or negedge rst_n)
        if (!rst_n) req <= 1'b0; else if (ack) req <= 1'b0; else if (idle && send) req <= 1'b1;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin idle <= 1'b1; busy <= 1'b0; data_a <= '0; end
        else begin
            idle <= (idle && !send) || (busy && !req);
            busy <= (idle && send) || (busy && req);
            if (idle && send) data_a <= d;
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin {r3, r2, r1} <= '0; ack <= 1'b0; data_b <= '0; end
        else begin
            {r3, r2, r1} <= {r2, r1, req};
            ack <= r2 && !r3;
            if (r2 && !r3) data_b <= data_a;
        end
    assign q = data_b;
    assign o = aux;
endmodule

// ── Not decided ─────────────────────────────────────────────────────────

// Without a reset the sender can start in the middle of a transfer.
module open_start (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                   output logic [7:0] q, output logic o);
    typedef enum logic [1:0] {IDLE, BUSY, DROP} state_t;
    state_t state;
    logic req_a, r1, r2, ack_b, ack_s;
    logic [7:0] data_a, data_b;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack_b), .q(ack_s));
    always_ff @(posedge clk_a)
        case (state)
            IDLE: if (send) begin state <= BUSY; req_a <= 1'b1; data_a <= d; end
            BUSY: if (ack_s) begin state <= DROP; req_a <= 1'b0; end
            default: if (!ack_s) state <= IDLE;
        endcase
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; if (r2) data_b <= data_a; end
    assign q = data_b;
    assign o = aux;
endmodule

// The capture uses the first synchronizer stage, which can be metastable.
module open_one_stage (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, r1, ack_b;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack(ack_b), .d, .req, .data);
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req; if (r1 != ack_b) begin ack_b <= r1; data_b <= data; end end
    assign q = data_b;
    assign o = aux;
endmodule

// A gate primitive reads the payload, and the model does not cover those.
module open_primitive (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, ack, req_s;
    logic [7:0] data, data_b;
    wire parity;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    xor u_parity (parity, data[0], data[1], data[2], data[3], data[4], data[5], data[6], data[7]);
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (req_s != ack) begin ack <= req_s; data_b <= data; end
        else if (parity) data_b <= '0;
    assign q = data_b;
    assign o = aux;
endmodule

// A latch opens a second load. It is closed whenever a transfer is open.
module open_latch (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                   output logic [7:0] q, output logic o);
    logic req, ack, ack_s, free;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_latch if (req != ack_s) free = 1'b0; else if (aux) free = 1'b1;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else if (send && req == ack_s) begin req <= ~req; data_a <= d; end
        else if (free) data_a <= d;
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// Two blocks write different bits, one of them in a loop. Only the bits of the other one change late.
module run_shared_word (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, ack, ack_s, moved;
    logic [5:0] data_h;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    wire load = send && req == ack_s;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin
            req <= 1'b0;
            moved <= 1'b0;
            data_h <= '0;
            for (int i = 0; i < 2; i++) data_a[i] <= 1'b0;
        end else begin
            moved <= load;
            if (load) begin
                req <= ~req;
                data_h <= d[7:2];
                for (int i = 0; i < 2; i++) data_a[i] <= d[i];
            end
        end
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) data_a[7:2] <= '0; else if (moved) data_a[7:2] <= data_h;
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// The model does not cover the `break` of the loop that loads data_b.
module open_break (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                   output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack_b; a2 <= a1; if (send && req_a == a2) begin req_a <= ~req_a; data_a <= d; end end
    wire take = r2 != ack_b;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; end
    always_ff @(posedge clk_b)
        if (take) for (int i = 0; i < 8; i++) begin if (aux) break; data_b[i] <= data_a[i]; end
    assign q = data_b;
    assign o = aux;
endmodule

// 40,960 bits of storage.
module open_wide (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                  output logic [7:0] q, output logic o);
    logic [7:0] data_a [5120];
    logic [7:0] data_b;
    logic [12:0] at_a, at_b;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) at_a <= '0; else at_a <= at_a + 13'd1;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) at_b <= '0; else at_b <= at_b + 13'd1;
    always_ff @(posedge clk_a) if (send) data_a[at_a] <= d;
    always_ff @(posedge clk_b) data_b <= data_a[at_b];
    assign q = data_b;
    assign o = aux;
endmodule

// The request never leaves, so there is no transfer to judge.
module open_unused (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                    output logic [7:0] q, output logic o);
    logic req, ack, ack_s;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else begin if (send && ack_s) req <= ~req; if (send && req == ack_s) data_a <= d; end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// Only the first stage of the synchronizer waits for aux. A value that settles late there can reach
// the second stage twice, first as the new one and then as the old one.
module open_kept_stage (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, r1, r2, ack;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) {r2, r1} <= '0;
        else begin r2 <= r1; if (aux) r1 <= req; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (r2 != ack) begin ack <= r2; data_b <= data; end
    assign q = data_b;
    assign o = 1'b0;
endmodule

// The same clear, but it comes from flops that release it on clk_a.
module open_split_state (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    hold_clear #(1) u (.*);
endmodule

// A flop clears both ends at once. The payload is held, but only as every register sees that in the same clock period.
module open_clear_both (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, ack, clear;
    logic [7:0] data;
    wire rst_all_n = rst_n & ~clear;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) clear <= 1'b0; else clear <= aux;
    hold_tx u_tx (.clk(clk_a), .rst_n(rst_all_n), .valid(send), .ack, .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n(rst_all_n), .req, .data, .ack, .q);
    assign o = clear;
endmodule

// A pin reloads the payload and stops the receiver for an edge. The payload is held: a pulse at an edge of clk_a
// does both, and is over before the receiver goes on.
module open_brief_pin (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, r2, ack, ack_s, stop;
    logic [7:0] data_a, data_b;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(r2));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else if (aux) data_a <= d;
        else if (send && req == ack_s) begin req <= ~req; data_a <= d; end
    always_ff @(posedge clk_b or posedge aux or negedge rst_n)
        if (!rst_n) stop <= 1'b0; else if (aux) stop <= 1'b1; else stop <= 1'b0;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (r2 != ack && !stop && !aux) begin ack <= r2; data_b <= data_a; end
    assign q = data_b;
    assign o = req;
endmodule

// A pin stops the source at once and for good, and the receiver sees the pin two edges later. The payload is held.
module open_pin_stops (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic stop, r1, r2, r3;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or posedge aux or negedge rst_n)
        if (!rst_n) stop <= 1'b0; else if (aux) stop <= 1'b1;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) data_a <= '0; else if (!stop) data_a <= d;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) {r3, r2, r1} <= '0; else {r3, r2, r1} <= {r2, r1, aux};
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) data_b <= '0; else if (r2 && !r3) data_b <= data_a;
    assign q = data_b;
    assign o = send;
endmodule

// A pin sets the flop that opens the capture at any time. With BOTH the acknowledge waits for that flop
// as well, and the two can disagree about a change close to a clock edge.
module hold_trigger #(parameter bit BOTH = 0) (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                                               output logic [7:0] q, output logic o);
    logic ready, req, req_s, ack;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_b or posedge aux) if (aux) ready <= 1'b1; else if (req_s != ack) ready <= 1'b0;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else begin
            if (ready || !BOTH) ack <= req_s;
            if (ready && req_s != ack) data_b <= data;
        end
    assign q = data_b;
    assign o = ready;
endmodule
module open_trigger (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                     output logic [7:0] q, output logic o);
    hold_trigger #(1) u (.*);
endmodule

// A flop of clk_b holds back the load without a synchronizer. The model does not cover $onehot, and
// because of the struct that logic seems to feed itself.
module open_struct_logic (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    struct packed { logic go, any, zero; } s;
    logic go_b, busy, req, ack, ack_s, req_s, req_q;
    logic [7:0] data_a, data_b;
    assign s.zero = 1'b0;
    assign s.any = $onehot({s.zero, go_b});
    assign s.go = $onehot({s.any, 1'b0});
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin busy <= 1'b0; req <= 1'b0; data_a <= '0; end
        else if (!busy && !ack_s && send && s.go) begin busy <= 1'b1; req <= 1'b1; data_a <= d; end
        else if (busy && ack_s) begin busy <= 1'b0; req <= 1'b0; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin go_b <= 1'b0; req_q <= 1'b0; ack <= 1'b0; data_b <= '0; end
        else begin
            go_b <= aux;
            req_q <= req_s;
            ack <= req_s;
            if (req_s && !req_q) data_b <= data_a ^ {8{s.any}};
        end
    assign q = data_b;
    assign o = 1'b0;
endmodule

// ── Held, but captured under an unsettled signal ────────────────────────

// A pin gates the capture. It can change close to clk_b.
module raw_enable (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                   output logic [7:0] q, output logic o);
    logic req, ack, req_s;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (aux && req_s != ack) begin ack <= req_s; data_b <= data; end
    assign q = data_b;
    assign o = 1'b0;
endmodule

// One flop samples the pin that gates the capture. The reset of that flop does not settle it.
module raw_pin (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2, ready;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack_b; a2 <= a1; if (send && req_a == a2) begin req_a <= ~req_a; data_a <= d; end end
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) ready <= 1'b0; else ready <= aux;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; if (ready && r2 != ack_b) begin ack_b <= r2; data_b <= data_a; end end
    assign q = data_b;
    assign o = ready;
endmodule

// The same flop with a synchronized reset.
module raw_reset_pin (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic rst_b_n, ready, req, req_s, ack;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_rst (.clk(clk_b), .rst_n, .d(1'b1), .q(rst_b_n));
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_b or negedge rst_b_n) if (!rst_b_n) ready <= 1'b0; else ready <= aux;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (ready && req_s != ack) begin ack <= req_s; data_b <= data; end
    assign q = data_b;
    assign o = ready;
endmodule

module raw_trigger (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                    output logic [7:0] q, output logic o);
    hold_trigger u (.*);
endmodule

// A flop of clk_a opens the clock gate of data_b.
module raw_clock_gate (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic open_a, en_l, req, req_s, ack;
    logic [7:0] data, data_b;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) open_a <= 1'b0; else open_a <= aux;
    always_latch if (!clk_b) en_l = open_a && req_s != ack;
    wire gclk_b = clk_b & en_l;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) ack <= 1'b0; else ack <= req_s;
    always_ff @(posedge gclk_b) data_b <= data;
    assign q = data_b;
    assign o = open_a;
endmodule

// A round trip separates the load from the request, but the request itself
// opens the capture without a synchronizer.
module raw_request (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                    output logic [7:0] q, output logic o);
    typedef enum logic [1:0] {IDLE, LOADED, OPEN} state_t;
    state_t state;
    logic ping, pong, pong_s, req, seen, seen_s;
    logic [7:0] data_a, data_b;
    hold_sync2 u_ping (.clk(clk_b), .rst_n, .d(ping), .q(pong));
    hold_sync2 u_pong (.clk(clk_a), .rst_n, .d(pong), .q(pong_s));
    hold_sync2 u_seen (.clk(clk_a), .rst_n, .d(seen), .q(seen_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin state <= IDLE; ping <= 1'b0; req <= 1'b0; data_a <= '0; end
        else case (state)
            IDLE: if (send && !pong_s && !seen_s) begin data_a <= d; ping <= 1'b1; state <= LOADED; end
            LOADED: if (pong_s) begin req <= 1'b1; state <= OPEN; end
            default: if (seen_s) begin req <= 1'b0; ping <= 1'b0; state <= IDLE; end
        endcase
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin seen <= 1'b0; data_b <= '0; end
        else begin seen <= req; if (req) data_b <= data_a; end
    assign q = data_b;
    assign o = aux;
endmodule

// The capture also reads mode_a, which follows the acknowledge without a synchronizer.
module raw_mode (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                 output logic [7:0] q, output logic o);
    logic req, ack, ack_s, req_s, mode_a;
    logic [7:0] data_a, data_b;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; mode_a <= 1'b0; data_a <= '0; end
        else begin
            if (send && req == ack_s) begin req <= ~req; data_a <= d; end
            if (aux && req == ack) mode_a <= ~mode_a;
        end
    wire take = req_s != ack;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (take) begin ack <= req_s; data_b <= data_a ^ {8{mode_a}}; end
    assign q = data_b;
    assign o = 1'b0;
endmodule

// A pin clears the sender without a clock. That breaks an open transfer, unless a declaration
// makes the pin a reset.
module sgdc_clear (input logic clk_a, clk_b, rst_n, wipe, send, input logic [7:0] d, output logic [7:0] q);
    logic req, ack;
    logic [7:0] data;
    wire clear_n = rst_n & ~wipe;
    hold_tx u_tx (.clk(clk_a), .rst_n(clear_n), .valid(send), .ack, .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
endmodule

// The only reset is not named like one. The payload has none, and one of its bits steers the receiver.
module sgdc_pok (input logic clk_a, clk_b, pok, send, input logic [7:0] d, output logic [7:0] q);
    logic req, a1, a2, r1, r2, ack, write;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge pok)
        if (!pok) {req, a2, a1} <= '0;
        else begin {a2, a1} <= {a1, ack}; if (send && req == a2) req <= ~req; end
    always_ff @(posedge clk_a) if (send && req == a2) data_a <= d;
    always_ff @(posedge clk_b or negedge pok)
        if (!pok) begin {write, ack, r2, r1} <= '0; data_b <= '0; end
        else begin
            {r2, r1} <= {r1, req};
            if (write) begin write <= 1'b0; ack <= r2; data_b <= data_a; end
            else if (r2 != ack) begin if (data_a[7]) write <= 1'b1; else ack <= r2; end
        end
    assign q = data_b;
endmodule

// Each side has its own reset: a field of a port, and a bit of another field. Their generate blocks have no name.
module sgdc_fields (input logic clk_a, clk_b, send,
                    input struct packed {logic sender; logic [1:0] receiver;} wipe,
                    input logic [7:0] d, output logic [7:0] q);
    logic req, ack;
    logic [7:0] data;
    if (1) begin
        hold_tx u_tx (.clk(clk_a), .rst_n(~wipe.sender), .valid(send), .ack, .d, .req, .data);
    end
    for (genvar i = 0; i < 1; i++) begin
        hold_rx u_rx (.clk(clk_b), .rst_n(~wipe.receiver[1]), .req, .data, .ack, .q);
    end
endmodule

// The request is synchronized on clk_b and used on clk_c. That is safe only if
// both clocks are declared to tick together.
module sgdc_clock (input logic clk_a, clk_b, clk_c, rst_n, send, input logic [7:0] d, output logic [7:0] q);
    logic req, a1, a2, r1, r2, ack;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; a1 <= 1'b0; a2 <= 1'b0; data_a <= '0; end
        else begin
            a1 <= ack;
            a2 <= a1;
            if (a2) req <= 1'b0;
            else if (send && !req) begin req <= 1'b1; data_a <= d; end
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; end
        else begin r1 <= req; r2 <= r1; end
    always_ff @(posedge clk_c or negedge rst_n) if (!rst_n) ack <= 1'b0; else ack <= r2;
    if (1) begin : g_take // the flop is named after this scope, but the module declares it
        always_ff @(posedge clk_c or negedge rst_n) if (!rst_n) data_b <= '0; else if (r2) data_b <= data_a;
    end
    assign q = data_b;
endmodule

// No reset: the handshake starts right only if the declared initial values are loaded.
module held_initial (input logic clk_a, clk_b, send, input logic [7:0] d, output logic [7:0] q);
    logic req = 1'b0, r1 = 1'b0, r2 = 1'b0, a1 = 1'b0, a2 = 1'b0;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a) begin
        {a2, a1} <= {a1, r2};
        if (send && !req && !a2) begin req <= 1'b1; data_a <= d; end
        else if (a2) req <= 1'b0;
    end
    always_ff @(posedge clk_b) begin {r2, r1} <= {r1, req}; if (r2) data_b <= data_a; end
    assign q = data_b;
endmodule

// Each side resets itself after power-up, asynchronously and with 1 as the idle level.
module hold_power_on (input logic clk, output logic rst_n);
    logic m = 1'b0, q = 1'b0;
    always_ff @(posedge clk) {q, m} <= {m, 1'b1};
    assign rst_n = q;
endmodule

module held_power_on (input logic clk_a, clk_b, send, input logic [7:0] d, output logic [7:0] q);
    logic rst_a, rst_b, req_n, r1, r2, ack_n, a1, a2;
    logic [7:0] data_a, data_b;
    hold_power_on u_a (.clk(clk_a), .rst_n(rst_a));
    hold_power_on u_b (.clk(clk_b), .rst_n(rst_b));
    always_ff @(posedge clk_a or negedge rst_a)
        if (!rst_a) {req_n, a2, a1} <= '1;
        else begin {a2, a1} <= {a1, ack_n}; req_n <= req_n ? !(send && a2) : !a2; end
    always_ff @(posedge clk_b or negedge rst_b)
        if (!rst_b) {ack_n, r2, r1} <= '1;
        else {ack_n, r2, r1} <= {r2, r1, req_n};
    always_ff @(posedge clk_a) if (send && req_n && a2) data_a <= d;
    always_ff @(posedge clk_b) if (!r2 && ack_n) data_b <= data_a;
    assign q = data_b;
endmodule

// The same transfer with a net as the load condition.
module raw_initial (input logic clk_a, clk_b, send, input logic [7:0] d, output logic [7:0] q);
    logic req = 1'b0, r1 = 1'b0, r2 = 1'b0, a1 = 1'b0, a2 = 1'b0;
    logic [7:0] data_a, data_b;
    wire take = r2;
    always_ff @(posedge clk_a) begin
        {a2, a1} <= {a1, r2};
        if (send && !req && !a2) begin req <= 1'b1; data_a <= d; end
        else if (a2) req <= 1'b0;
    end
    always_ff @(posedge clk_b) begin {r2, r1} <= {r1, req}; if (take) data_b <= data_a; end
    assign q = data_b;
endmodule

// A third clock (aux) can start the transfer as well. If that is used before it settles, the word and the
// request can leave while busy stays 0, and the next clock loads the word again. svlens does not model $onehot.
module third_start #(parameter int STAGES = 1, parameter bit OPAQUE = 0) (
    input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d, output logic [7:0] q);
    logic go, busy, req, ack;
    logic [STAGES-1:0] go_s;
    logic [2:0] ack_s, req_s;
    logic [7:0] data_a, data_b;
    wire go_q = go_s[STAGES-1];
    wire start = OPAQUE ? $onehot({1'b0, go_q}) : go_q;
    wire load = (send || start) && !busy;
    wire take = req_s[2] != ack;
    always_ff @(posedge aux or negedge rst_n) if (!rst_n) go <= 1'b0; else go <= d[0];
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin go_s <= '0; ack_s <= '0; busy <= 1'b0; req <= 1'b0; data_a <= '0; end
        else begin
            go_s <= STAGES'({go_s, go});
            ack_s <= {ack_s[1:0], ack};
            if (load) begin busy <= 1'b1; req <= ~req; data_a <= d; end
            else if (req == ack_s[2]) busy <= 1'b0;
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin req_s <= '0; ack <= 1'b0; data_b <= '0; end
        else begin
            req_s <= {req_s[1:0], req};
            if (take) begin ack <= req_s[2]; data_b <= data_a; end
        end
    assign q = data_b;
endmodule

// Scopes that repeat a name. The first two receivers wait for the request. The
// third one takes a payload that reloads on every clock, and the last one, a
// variable of its block, reads data_a at any time.
module scopes (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d, output logic [7:0] q);
    logic req, a1, a2, r1, r2, ack;
    logic [7:0] data_b, seen;
    wire load = send && req == a2;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack; a2 <= a1; if (load) req <= ~req; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack <= 1'b0; end
        else begin r1 <= req; r2 <= r1; ack <= r2; end
    if (1) begin : g_tx
        logic [7:0] data_a;
        always_ff @(posedge clk_a) if (load) data_a <= d;
    end
    always_ff @(posedge clk_b) if (r2 != ack) data_b <= g_tx.data_a;
    if (1) begin : g_rx
        logic [7:0] data_b;
        always_ff @(posedge clk_b) if (r2 != ack) data_b <= g_tx.data_a;
    end
    if (1) begin : g_ch
        logic [7:0] data_a, data_b;
        if (1) begin : g_tx
            always_ff @(posedge clk_a) data_a <= d;
        end
        if (1) begin : g_rx
            always_ff @(posedge clk_b) if (r2 != ack) data_b <= data_a;
        end
    end
    if (1) begin : g_mon
        always_ff @(posedge clk_b) begin : sample
            logic [7:0] data_b;
            if (aux) data_b <= g_tx.data_a;
            seen <= data_b;
        end
    end
    assign q = data_b ^ g_rx.data_b ^ g_ch.data_b ^ seen;
endmodule

// Two clocks (clk_b and aux) take the payload. The sender waits for both of them, or only for clk_b.
module receivers #(parameter bit BOTH = 1) (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                                            output logic [7:0] q);
    logic req, r1, r2, ack_b;
    logic [1:0] back_b, back_c;
    logic [7:0] data_a, data_b;
    wire idle = req == back_b[1] && (!BOTH || req == back_c[1]);
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; back_b <= '0; back_c <= '0; data_a <= '0; end
        else begin
            back_b <= {back_b[0], ack_b};
            back_c <= {back_c[0], g_c.ack};
            if (send && idle) begin req <= ~req; data_a <= d; end
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req; r2 <= r1; ack_b <= r2; if (r2 != ack_b) data_b <= data_a; end
    if (1) begin : g_c
        logic ack;
        logic [1:0] sync;
        logic [7:0] data_b;
        always_ff @(posedge aux or negedge rst_n)
            if (!rst_n) begin sync <= '0; ack <= 1'b0; data_b <= '0; end
            else begin sync <= {sync[0], req}; ack <= sync[1]; if (sync[1] != ack) data_b <= data_a; end
    end
    assign q = data_b ^ g_c.data_b;
endmodule
