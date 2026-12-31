// Bundled data captured under a synchronized request (tests/test_cdc_payload_hold.py).
// held_*: the source keeps data_a until the receiver has taken it.
// run_*:  data_a can change while the receiver captures it.
// All of these have the same ports. The payload is data_a, its receiver data_b.

// ── Held ────────────────────────────────────────────────────────────────

// Four-phase: loads only with request and acknowledge both low.
module held_4phase (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                    output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; end
        else if (!req_a && !a2 && send) begin req_a <= 1'b1; data_a <= d; end
        else if (a2) req_a <= 1'b0;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack_b; a2 <= a1; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; if (r2) data_b <= data_a; end
    assign q = data_b;
    assign o = aux;
endmodule

// Two-phase: a toggle is outstanding until the acknowledge matches it.
module held_2phase (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                    output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; end
        else if (send && req_a == a2) begin req_a <= ~req_a; data_a <= d; end
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack_b; a2 <= a1; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; if (r2 != ack_b) begin ack_b <= r2; data_b <= data_a; end end
    assign q = data_b;
    assign o = aux;
endmodule

// The hold comes from a state machine and a next-value net.
module held_fsm (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                 output logic [7:0] q, output logic o);
    typedef enum logic [1:0] {IDLE, BUSY, DROP} state_t;
    state_t state_q, state_d;
    logic req_a, req_d, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_d, data_b;
    always_comb begin
        state_d = state_q;
        req_d = req_a;
        data_d = data_a;
        unique case (state_q)
            IDLE: if (send) begin state_d = BUSY; req_d = 1'b1; data_d = d; end
            BUSY: if (a2) begin state_d = DROP; req_d = 1'b0; end
            DROP: if (!a2) state_d = IDLE;
            default: state_d = IDLE;
        endcase
    end
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin state_q <= IDLE; req_a <= 1'b0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin state_q <= state_d; req_a <= req_d; data_a <= data_d; a1 <= ack_b; a2 <= a1; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; if (r2) data_b <= data_a; end
    assign q = data_b;
    assign o = aux;
endmodule

// A holding register and its copy: request and payload move together.
module held_copy (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                  output logic [7:0] q, output logic o);
    logic req_h, req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_h, data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_h <= 1'b0; data_h <= '0; req_a <= 1'b0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin
            a1 <= ack_b;
            a2 <= a1;
            req_a <= req_h;
            data_a <= data_h;
            if (send && req_h == a2) begin req_h <= ~req_h; data_h <= d; end
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; if (r2 != ack_b) begin ack_b <= r2; data_b <= data_a; end end
    assign q = data_b;
    assign o = aux;
endmodule

// A one-bit payload needs the same hold as a bus.
module held_bit (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                 output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2, data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= 1'b0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack_b; a2 <= a1; if (send && req_a == a2) begin req_a <= ~req_a; data_a <= d[0]; end end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= 1'b0; end
        else begin r1 <= req_a; r2 <= r1; if (r2 != ack_b) begin ack_b <= r2; data_b <= data_a; end end
    assign q = {7'b0, data_b};
    assign o = aux;
endmodule

// Transmitter, synchronizers and receiver in separate modules.
module hold_sync2 (input logic clk, rst_n, d, output logic q);
    logic m;
    always_ff @(posedge clk or negedge rst_n) if (!rst_n) {q, m} <= 2'b0; else {q, m} <= {m, d};
endmodule

module hold_rx (input logic clk, rst_n, req, input logic [7:0] data, output logic ack, output logic [7:0] q);
    logic req_s, take, ack_q;
    logic [7:0] data_b;
    hold_sync2 u_sync (.clk, .rst_n, .d(req), .q(req_s));
    assign take = req_s != ack_q;
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) begin ack_q <= 1'b0; data_b <= '0; end
        else if (take) begin ack_q <= req_s; data_b <= data; end
    assign ack = ack_q;
    assign q = data_b;
endmodule

module hold_tx (input logic clk, rst_n, valid, ack, input logic [7:0] d, output logic req, output logic [7:0] data);
    logic ack_s, ready, req_q;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk, .rst_n, .d(ack), .q(ack_s));
    assign ready = req_q == ack_s;
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) begin req_q <= 1'b0; data_a <= '0; end
        else if (valid && ready) begin req_q <= ~req_q; data_a <= d; end
    assign req = req_q;
    assign data = data_a;
endmodule

module held_modules (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                     output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// ── Not held ────────────────────────────────────────────────────────────

// The acknowledge only reaches an output: data_a reloads on every clock.
module run_ack_output (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin req_a <= send; data_a <= d; a1 <= ack_b; a2 <= a1; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; if (r2) data_b <= data_a; end
    assign q = data_b;
    assign o = a2 ^ aux;
endmodule

// data_a has an enable, but not one that follows the handshake.
module run_other_enable (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin
            a1 <= ack_b;
            a2 <= a1;
            if (send && req_a == a2) req_a <= ~req_a;
            if (aux) data_a <= d;
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; if (r2 != ack_b) begin ack_b <= r2; data_b <= data_a; end end
    assign q = data_b;
    assign o = a2;
endmodule

// The acknowledge is in the load condition but does not block the load.
module run_ack_or (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                   output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin
            a1 <= ack_b;
            a2 <= a1;
            if (send && req_a == a2) req_a <= ~req_a;
            if (send || req_a == a2) data_a <= d;
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; if (r2 != ack_b) begin ack_b <= r2; data_b <= data_a; end end
    assign q = data_b;
    assign o = aux;
endmodule

// The acknowledge test is inverted: data_a loads while a request is open.
module run_ack_inverted (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin
            a1 <= ack_b;
            a2 <= a1;
            if (send && req_a == a2) req_a <= ~req_a;
            if (send && req_a != a2) data_a <= d;
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; if (r2 != ack_b) begin ack_b <= r2; data_b <= data_a; end end
    assign q = data_b;
    assign o = aux;
endmodule

// Four-phase, but the next load does not wait for the acknowledge to fall.
module run_early_load (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin
            a1 <= ack_b;
            a2 <= a1;
            if (!req_a && send) begin req_a <= 1'b1; data_a <= d; end
            else if (a2) req_a <= 1'b0;
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; if (r2) data_b <= data_a; end
    assign q = data_b;
    assign o = aux;
endmodule

// The receiver acknowledges one clock before it captures. Only a source
// clock faster than the receiver's can reload in that window.
module run_early_ack (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic req_a, r1, r2, r3, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack_b; a2 <= a1; if (send && req_a == a2) begin req_a <= ~req_a; data_a <= d; end end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; r3 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; r3 <= ack_b; if (ack_b != r3) data_b <= data_a; end
    assign q = data_b;
    assign o = aux;
endmodule

// data_a copies the holding register one clock after the request leaves.
module run_late_copy (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_h, data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_h <= '0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin
            a1 <= ack_b;
            a2 <= a1;
            data_a <= data_h;
            if (send && req_a == a2) begin req_a <= ~req_a; data_h <= d; end
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; if (r2 != ack_b) begin ack_b <= r2; data_b <= data_a; end end
    assign q = data_b;
    assign o = aux;
endmodule

// A one-bit payload that reloads on every clock. The other bit of data_b has no driver.
module run_bit (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2, data_a;
    logic [1:0] data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= 1'b0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin data_a <= d[0]; a1 <= ack_b; a2 <= a1; if (send && req_a == a2) req_a <= ~req_a; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b[0] <= 1'b0; end
        else begin r1 <= req_a; r2 <= r1; if (r2 != ack_b) begin ack_b <= r2; data_b[0] <= data_a; end end
    assign q = {6'b0, data_b};
    assign o = aux;
endmodule

// The free-running payload register sits in another module.
module hold_tx_free (input logic clk, rst_n, valid, ack, input logic [7:0] d, output logic req, output logic [7:0] data);
    logic ack_s, req_q;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk, .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) begin req_q <= 1'b0; data_a <= '0; end
        else begin data_a <= d; if (valid && req_q == ack_s) req_q <= ~req_q; end
    assign req = req_q;
    assign data = data_a;
endmodule

module run_modules (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                    output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    hold_tx_free u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// The payload is a free-running counter: no environment can hold it.
module run_counter (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                    output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin data_a <= data_a + 8'd1; a1 <= ack_b; a2 <= a1; if (send && req_a == a2) req_a <= ~req_a; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; if (r2 != ack_b) begin ack_b <= r2; data_b <= data_a; end end
    assign q = data_b;
    assign o = aux ^ (^d);
endmodule
