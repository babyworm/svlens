// One design for each rule of the payload hold search that the other two files leave open
// (tests/test_cdc_payload_hold.py). hold_search.sv explains the names and has the helpers.

// hold_tx with a second condition that loads the payload.
module hold_tx_again (input logic clk, rst_n, valid, ack, again, input logic [7:0] d,
                      output logic req, output logic [7:0] data);
    logic ack_s;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk, .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else if (valid && req == ack_s) begin req <= ~req; data_a <= d; end
        else if (again) data_a <= d;
    assign data = data_a;
endmodule

// hold_rx with an enable, a mode that decides how the payload is stored, and a condition that clears it.
module hold_rx_mode (input logic clk, rst_n, req, en, mode, clear, input logic [7:0] data,
                     output logic ack, output logic [7:0] q);
    logic req_s;
    logic [7:0] data_b;
    hold_sync2 u_sync (.clk, .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (en && req_s != ack) begin ack <= req_s; data_b <= mode ? data : ~data; end
        else if (clear) data_b <= '0;
    assign q = data_b;
endmodule

// hold_tx_again and hold_rx that meet in an interface. For its modports data_a is the upper word.
interface hold_if;
    logic req, ack;
    logic [1:0][7:0] words;
    modport tx (output req, .data_a(words[1]), input ack);
    modport rx (input req, .data_a(words[1]), output ack);
endinterface

module hold_if_tx (input logic clk, rst_n, valid, again, input logic [7:0] d, hold_if.tx link);
    logic ack_s;
    hold_sync2 u_sync (.clk, .rst_n, .d(link.ack), .q(ack_s));
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) begin link.req <= 1'b0; link.data_a <= '0; end
        else if (valid && link.req == ack_s) begin link.req <= ~link.req; link.data_a <= d; end
        else if (again) link.data_a[3] <= d[3];
endmodule

module hold_if_rx (input logic clk, rst_n, hold_if.rx link, output logic [7:0] q);
    logic req_s;
    logic [7:0] data_b;
    hold_sync2 u_sync (.clk, .rst_n, .d(link.req), .q(req_s));
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) begin link.ack <= 1'b0; data_b <= '0; end
        else if (req_s != link.ack) begin link.ack <= req_s; data_b <= link.data_a; end
    assign q = data_b;
endmodule

// A bit of the receiver.
module hold_lane (input logic clk, rst_n, take, data, output logic q);
    logic data_b;
    always_ff @(posedge clk or negedge rst_n) if (!rst_n) data_b <= 1'b0; else if (take) data_b <= data;
    assign q = data_b;
endmodule

// Two words. One waits for the handshake, the other can change at any time.
module hold_words #(parameter HELD = 0) (input logic clk, load, again, input logic [7:0] d,
                                         output logic [1:0][7:0] data_a);
    always_ff @(posedge clk) if (load) data_a[HELD] <= d;
    always_ff @(posedge clk) if (again) data_a[1 - HELD] <= d;
endmodule

// ── Held ────────────────────────────────────────────────────────────────

// Both halves reach the request, the acknowledge and the payload through modports.
module held_interface (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    hold_if link ();
    hold_if_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .again(1'b0), .d, .link(link));
    hold_if_rx u_rx (.clk(clk_b), .rst_n, .link(link), .q);
    assign o = aux;
endmodule

// `first` always reaches clk_b no later than `second`, which leaves a clock after it.
module held_in_order (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic first, second, x2, y2, broken, ack_b, ack_s;
    logic [7:0] data_a, data_b;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack_b), .q(ack_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin first <= 1'b0; second <= 1'b0; data_a <= '0; end
        else begin
            second <= first;
            if (send && !first && !second && !ack_s) begin first <= 1'b1; data_a <= d; end
            else if (ack_s) first <= 1'b0;
        end
    hold_sync2 u_first (.clk(clk_b), .rst_n, .d(first), .q(x2));
    hold_sync2 u_second (.clk(clk_b), .rst_n, .d(second), .q(y2));
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin broken <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin
            ack_b <= y2;
            if (y2 && !x2 && !ack_b) broken <= 1'b1;
            if (broken || (y2 && !ack_b)) data_b <= data_a;
        end
    assign q = data_b;
    assign o = aux;
endmodule

// `done` clears `live` at once, so an edge never finds both of them set.
module held_quick_clear (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic req, ack, req_s, live, done, both;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_b or posedge done) if (done) live <= 1'b0; else if (req_s != ack) live <= 1'b1;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; done <= 1'b1; both <= 1'b0; data_b <= '0; end
        else begin
            done <= live;
            both <= live && done;
            if (req_s != ack || both) begin ack <= req_s; data_b <= data; end
        end
    assign q = data_b;
    assign o = aux;
endmodule

// The reset is active only while both of its inputs are, so either of them may be asserted alone.
module held_voted_reset (input logic clk_a, clk_b, rst_a_n, rst_b_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    wire rst_n = rst_a_n | rst_b_n;
    always_ff @(posedge clk_a) begin a1 <= ack_b; a2 <= a1; end
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; end
        else if (send && req_a == a2) begin req_a <= ~req_a; data_a <= d; end
    always_ff @(posedge clk_b) begin r1 <= req_a; r2 <= r1; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack_b <= 1'b0; data_b <= '0; end
        else if (r2 != ack_b) begin ack_b <= r2; data_b <= data_a; end
    assign q = data_b;
    assign o = aux;
endmodule

// The resets have unusual names, and the flops that copy another flop have none.
module held_unnamed_plain (input logic clk_a, clk_b, pok_a, pok_b, send, aux, input logic [7:0] d,
                            output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge pok_a) if (!pok_a) req_a <= 1'b0; else if (send && req_a == a2) req_a <= ~req_a;
    always_ff @(posedge clk_a) begin a1 <= ack_b; a2 <= a1; if (send && req_a == a2) data_a <= d; end
    always_ff @(posedge clk_b) begin r1 <= req_a; r2 <= r1; if (r2 != ack_b) data_b <= data_a; end
    always_ff @(posedge clk_b or negedge pok_b) if (!pok_b) ack_b <= 1'b0; else ack_b <= r2;
    assign q = data_b;
    assign o = aux;
endmodule

// Each flop has a reset pin of its own.
module held_many_resets (input logic clk_a, clk_b, rst0_n, rst1_n, rst2_n, rst3_n, rst4_n, rst5_n, send, aux,
                         input logic [7:0] d, output logic [7:0] q, output logic o);
    logic req, r1, r2, ack, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst0_n) if (!rst0_n) req <= 1'b0; else if (send && req == a2) req <= ~req;
    always_ff @(posedge clk_b or negedge rst1_n) if (!rst1_n) r1 <= 1'b0; else r1 <= req;
    always_ff @(posedge clk_b or negedge rst2_n) if (!rst2_n) r2 <= 1'b0; else r2 <= r1;
    always_ff @(posedge clk_b or negedge rst3_n) if (!rst3_n) ack <= 1'b0; else ack <= r2;
    always_ff @(posedge clk_a or negedge rst4_n) if (!rst4_n) a1 <= 1'b0; else a1 <= ack;
    always_ff @(posedge clk_a or negedge rst5_n) if (!rst5_n) a2 <= 1'b0; else a2 <= a1;
    always_ff @(posedge clk_a) if (send && req == a2) data_a <= d;
    always_ff @(posedge clk_b) if (r2 != ack) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule

// A synchronous reset.
module held_srst (input logic clk_a, clk_b, srst, send, aux, input logic [7:0] d,
                  output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a)
        if (srst) begin req_a <= 1'b0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack_b; a2 <= a1; if (send && req_a == a2) begin req_a <= ~req_a; data_a <= d; end end
    always_ff @(posedge clk_b)
        if (srst) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; end
        else begin r1 <= req_a; r2 <= r1; if (r2 != ack_b) begin ack_b <= r2; data_b <= data_a; end end
    assign q = data_b;
    assign o = aux;
endmodule

// A flop on each clock samples a second reset. The first one does not clear those flops.
module held_second_reset (input logic clk_a, clk_b, rst_n, srst, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic clear_a, clear_b, req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a) clear_a <= srst;
    always_ff @(posedge clk_b) clear_b <= srst;
    always_ff @(posedge clk_a)
        if (!rst_n || clear_a) begin req_a <= 1'b0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack_b; a2 <= a1; if (send && req_a == a2) req_a <= ~req_a; end
    always_ff @(posedge clk_b)
        if (!rst_n || clear_b) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; end
    always_ff @(posedge clk_a) if (send && req_a == a2) data_a <= d;
    always_ff @(posedge clk_b) if (r2 != ack_b) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule

// A soft reset clears the transfer, but not the synchronizer of the other reset.
module held_soft_reset (input logic clk_a, clk_b, rst_n, srst, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic rst_a_n, rst_b_n, req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    hold_sync2 u_rst_a (.clk(clk_a), .rst_n, .d(1'b1), .q(rst_a_n));
    hold_sync2 u_rst_b (.clk(clk_b), .rst_n, .d(1'b1), .q(rst_b_n));
    always_ff @(posedge clk_a or negedge rst_a_n)
        if (!rst_a_n) begin req_a <= 1'b0; a1 <= 1'b0; a2 <= 1'b0; end
        else if (srst) begin req_a <= 1'b0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack_b; a2 <= a1; if (send && req_a == a2) req_a <= ~req_a; end
    always_ff @(posedge clk_b or negedge rst_b_n)
        if (!rst_b_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; end
        else if (srst) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; end
    always_ff @(posedge clk_a) if (send && req_a == a2) data_a <= d;
    always_ff @(posedge clk_b) if (r2 != ack_b) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule

// A soft reset of the sender alone. The synchronizers have only the other reset.
module held_sender_reset (input logic clk_a, clk_b, rst_n, srst, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic req_a, a1, a2, r1, r2, ack_b, ready;
    logic [7:0] data_a, data_b;
    wire load = send && req_a == a2;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) {a2, a1} <= '0; else {a2, a1} <= {a1, ack_b};
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {r2, r1} <= '0; else {r2, r1} <= {r1, req_a};
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) req_a <= 1'b0; else if (srst) req_a <= 1'b0; else if (load) req_a <= ~req_a;
    always_ff @(posedge clk_a) if (load) data_a <= d;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ready <= 1'b0; ack_b <= 1'b0; end
        else begin ready <= ~ready; if (ready) ack_b <= r2; end
    always_ff @(posedge clk_b) if (ready && r2 != ack_b) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule

// Two synchronous resets. The request waits for one of many flops that sample other pins.
module held_wide_key (input logic clk_a, clk_b, rst_n, srst, aux, input logic [159:0] key, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic [159:0] key_q;
    logic clear_a, clear_b, req_a, a1, a2, r1, r2, ack_b;
    logic [7:0] data_a, data_b;
    wire load = |key_q && req_a == a2;
    always_ff @(posedge clk_a) begin clear_a <= srst; key_q <= key; end
    always_ff @(posedge clk_b) clear_b <= srst;
    always_ff @(posedge clk_a)
        if (!rst_n || clear_a) begin req_a <= 1'b0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack_b; a2 <= a1; if (load) req_a <= ~req_a; end
    always_ff @(posedge clk_a) if (load) data_a <= d;
    always_ff @(posedge clk_b)
        if (!rst_n || clear_b) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; end
    always_ff @(posedge clk_b) if (r2 != ack_b) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule

// srst resets the receiver. A synchronized copy of it frees the sender. Without WHOLE, the
// copy leaves an open request alone, so srst is not a reset of clk_a.
module run_copied_reset #(bit WHOLE = 1'b0) (input logic clk_a, clk_b, rst_n, srst, send, aux, input logic [7:0] d,
                                             output logic [7:0] q, output logic o);
    logic clear_b, c1, c2, busy, req_a, a1, a2, r1, r2, ack_b;
    logic [7:0] data_a, data_b;
    wire load = send && !busy && !c2;
    always_ff @(posedge clk_b) clear_b <= srst;
    always_ff @(posedge clk_a) begin c1 <= clear_b; c2 <= c1; a1 <= ack_b; a2 <= a1; end
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) busy <= 1'b0; else if (c2) busy <= 1'b0; else busy <= busy ? a2 != req_a : send;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) req_a <= 1'b0; else if (WHOLE && c2) req_a <= 1'b0; else if (load) req_a <= ~req_a;
    always_ff @(posedge clk_a) if (load) data_a <= d;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; end
        else if (srst) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; end
    always_ff @(posedge clk_b) if (r2 != ack_b) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule
module held_copied_reset (input logic clk_a, clk_b, rst_n, srst, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    run_copied_reset #(1'b1) u (.*);
endmodule

// srst resets the receiver, but only the data of the sender.
module run_data_reset (input logic clk_a, clk_b, rst_n, srst, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req_a, a1, a2, r1, r2, ack_b;
    logic [7:0] data_a, data_b;
    wire load = send && req_a == a2;
    always_ff @(posedge clk_a) begin a1 <= ack_b; a2 <= a1; end
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) req_a <= 1'b0; else if (load) req_a <= ~req_a;
    always_ff @(posedge clk_a) if (srst) data_a <= '0; else if (load) data_a <= d;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; end
        else if (srst) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; end
    always_ff @(posedge clk_b) if (r2 != ack_b) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule

// The register of the payload holds the request as well. srst frees the sender and leaves the
// request alone. With ALL, the receiver also captures the request.
module run_request_field #(bit ALL = 1'b0) (input logic clk_a, clk_b, rst_n, srst, send, aux, input logic [7:0] d,
                                            output logic [7:0] q, output logic o);
    typedef struct packed { logic req; logic [7:0] data; } word_t;
    word_t data_a, data_b;
    logic busy, a1, a2, r1, r2, ack_b;
    wire load = send && !busy;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) data_a <= '0; else if (load) data_a <= '{req: ~data_a.req, data: d};
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) busy <= 1'b0; else if (srst) busy <= 1'b0; else busy <= busy ? a2 != data_a.req : send;
    always_ff @(posedge clk_a) begin a1 <= ack_b; a2 <= a1; end
    always_ff @(posedge clk_b) begin r1 <= data_a.req; r2 <= r1; end
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) ack_b <= 1'b0; else ack_b <= r2;
    always_ff @(posedge clk_b) if (r2 != ack_b) data_b <= '{req: ALL && data_a.req, data: data_a.data};
    assign q = data_b.data;
    assign o = aux;
endmodule
module run_captured_request (input logic clk_a, clk_b, rst_n, srst, send, aux, input logic [7:0] d,
                             output logic [7:0] q, output logic o);
    run_request_field #(1'b1) u (.*);
endmodule

// srst frees the sender on the rising edge of clk_a. The falling edge launches the request.
module open_reset_edge (input logic clk_a, clk_b, rst_n, srst, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic busy, start, sent, req_a, done, a1, a2, r1, r2, ack_b;
    logic [7:0] data_a, data_b;
    wire load = send && !busy && !done;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) busy <= 1'b0; else if (srst) busy <= 1'b0; else busy <= busy ? !done || a2 != req_a : load;
    always_ff @(posedge clk_a) if (load) data_a <= d;
    always_ff @(negedge clk_a) start <= busy;
    always_ff @(negedge clk_a or negedge rst_n)
        if (!rst_n) begin sent <= 1'b0; req_a <= 1'b0; end
        else begin sent <= start; if (start && !sent) req_a <= ~req_a; end
    always_ff @(posedge clk_a) begin done <= sent; a1 <= ack_b; a2 <= a1; end
    always_ff @(posedge clk_b) begin r1 <= req_a; r2 <= r1; end
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) ack_b <= 1'b0; else ack_b <= r2;
    always_ff @(posedge clk_b) if (r2 != ack_b) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule

// The enable has no reset. It starts at 0 because it compares two flops that have one.
module held_settled_compare (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                             output logic [7:0] q, output logic o);
    logic req_a, a1, a2, r1, r2, r3, take, ack_b;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack_b; a2 <= a1; if (send && req_a == a2) req_a <= ~req_a; end
    always_ff @(posedge clk_a) if (send && req_a == a2) data_a <= d;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; r3 <= 1'b0; ack_b <= 1'b0; end
        else begin r1 <= req_a; r2 <= r1; r3 <= r2; ack_b <= r3; end
    always_ff @(posedge clk_b) begin take <= r2 != r3; if (take) data_b <= data_a; end
    assign q = data_b;
    assign o = aux;
endmodule

// The payload is written and read through the second member of a union.
module held_union (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                   output logic [7:0] q, output logic o);
    typedef union packed {logic [1:0][3:0] parts; logic [7:0] data_a;} word_t;
    word_t tx;
    logic req, ack, ack_s;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) req <= 1'b0; else if (send && req == ack_s) req <= ~req;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) tx.data_a <= '0; else if (send && req == ack_s) tx.data_a <= d;
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(tx.data_a), .ack, .q);
    assign o = aux;
endmodule

// A one-bit payload with a second flop behind the receiver, which looks like a synchronizer with early uses.
module held_early_use (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2, data_a, data_b, last;
    wire take = r2 != ack_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= 1'b0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin a1 <= ack_b; a2 <= a1; if (send && req_a == a2) begin req_a <= ~req_a; data_a <= d[0]; end end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= 1'b0; last <= 1'b0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; if (take) data_b <= data_a; last <= data_b; end
    assign q = {6'b0, last, data_b};
    assign o = aux;
endmodule

// Four synchronizer stages each way. The search makes enough nodes to drop some and build others again.
module held_deep (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                  output logic [7:0] q, output logic o);
    typedef enum logic [1:0] {IDLE, SETUP, OPEN, DROP} state_t;
    state_t state;
    logic full, req, ack, a1, a2, a3, a4, r1, r2, r3, r4;
    logic [2:0] count;
    logic [7:0] data_h, data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin {a4, a3, a2, a1} <= '0; full <= 1'b0; state <= IDLE; req <= 1'b0; data_h <= '0; end
        else begin
            {a4, a3, a2, a1} <= {a3, a2, a1, ack};
            if (state == IDLE && full) full <= 1'b0; else if (send) full <= 1'b1;
            if (send && !full) data_h <= d;
            case (state)
                IDLE: if (full) begin state <= SETUP; data_a <= data_h; end
                SETUP: begin state <= OPEN; req <= 1'b1; end
                OPEN: if (a4) begin state <= DROP; req <= 1'b0; end
                default: if (!a4) state <= IDLE;
            endcase
        end
    always_ff @(posedge clk_b)
        if (!rst_n) begin {r4, r3, r2, r1} <= '0; count <= '0; ack <= 1'b0; end
        else begin
            {r4, r3, r2, r1} <= {r3, r2, r1, req};
            if (!r4) count <= 3'd0; else if (count != 3'd3) count <= count + 3'd1;
            if (!r4) ack <= 1'b0; else if (count == 3'd2) ack <= 1'b1;
        end
    always_ff @(posedge clk_b) if (r4 && count == 3'd1) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule

// The second stage has an enable of its own, so it can only be late.
module held_gated_stage (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic req, ack, r1, r2;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack <= 1'b0; data_b <= '0; end
        else begin
            r1 <= req;
            if (aux) r2 <= r1;
            if (r2 != ack) begin ack <= r2; data_b <= data; end
        end
    assign q = data_b;
    assign o = aux;
endmodule

// The mode has a reset of its own.
module held_config_reset (input logic clk_a, clk_b, rst_n, por_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic req, ack, mode;
    logic [7:0] data;
    always_ff @(posedge clk_b or negedge por_n) if (!por_n) mode <= 1'b0; else if (aux) mode <= d[0];
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx_mode u_rx (.clk(clk_b), .rst_n, .req, .en(1'b1), .mode, .clear(1'b0), .data, .ack, .q);
    assign o = aux;
endmodule

// The synchronous reset needs a gated clock, so the gate has to open during the reset.
module held_gated_reset (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic open_a, clk_g, req, ack, a2;
    logic [7:0] data_a;
    always_latch if (!clk_a) open_a = aux;
    assign clk_g = clk_a & open_a;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(a2));
    always_ff @(posedge clk_g)
        if (!rst_n) req <= 1'b0; else if (send && req == a2) begin req <= ~req; data_a <= d; end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// All that the scan mode can do is to keep the reset from the flops. It has to stay low.
module held_scan_block (input logic clk_a, clk_b, rst_n, scan_mode, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    held_4phase u (.rst_n(rst_n | scan_mode), .*);
endmodule

// A counter reads a mask of six bits. The index has two values outside the mask.
module held_short_mask (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, ack, a2;
    logic [2:0] at;
    logic [5:0] mask;
    logic [7:0] data_a;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(a2));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; at <= '0; mask <= '1; data_a <= '0; end
        else begin
            at <= at == 3'd5 ? 3'd0 : at + 3'd1;
            if (aux) mask <= d[5:0];
            if (send && req == a2 && mask[at]) begin req <= ~req; data_a <= d; end
        end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// The acknowledge resets on a clock that only runs while it differs from the request. If it starts at 0, the
// gate stays closed during the reset, and that is as good. The gate of the payload never closes.
module held_reset_gate (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, req_s, ack, clk_ack, clk_on;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    hold_gate u_ack (.clk(clk_b), .en(req_s != ack), .test_en(1'b0), .gclk(clk_ack));
    hold_gate u_on (.clk(clk_b), .en(1'b1), .test_en(1'b0), .gclk(clk_on));
    always_ff @(posedge clk_ack) if (!rst_n) ack <= 1'b0; else ack <= req_s;
    always_ff @(posedge clk_on) if (req_s != ack) data_b <= data;
    assign q = data_b;
    assign o = aux;
endmodule

// The receiver runs on a counter that nothing resets, and its own reset waits for that clock.
module held_free_divider (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic req, ack, r1, r2;
    logic [2:0] count;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    always_ff @(posedge clk_b) count <= count + 3'd1;
    always_ff @(posedge count[2])
        if (!rst_n) {ack, r2, r1} <= '0; else {ack, r2, r1} <= {r2, r1, req};
    always_ff @(posedge count[2]) if (r2 != ack) data_b <= data;
    assign q = data_b;
    assign o = aux;
endmodule

// The pin that opens the gate during the reset does not stop the divider.
module held_divided_gate (input logic clk_a, clk_b, rst_n, send, aux, stop, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic req, ack, r1, r2, half, clk_g;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    always_ff @(posedge clk_b) if (!stop) half <= ~half;
    hold_gate u_g (.clk(half), .en(aux || rst_n), .test_en(1'b0), .gclk(clk_g));
    always_ff @(posedge half or negedge rst_n) if (!rst_n) {r2, r1} <= '0; else {r2, r1} <= {r1, req};
    always_ff @(posedge clk_g) if (!rst_n) ack <= 1'b0; else ack <= r2;
    always_ff @(posedge half) if (r2 != ack) data_b <= data;
    assign q = data_b;
    assign o = aux;
endmodule

// A pin opens the gate of the payload during the reset. The receiver takes the reset value at once.
module held_first_load (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, ack, ack_s, r1, r2, clk_g;
    logic [7:0] data_a, data_b;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    hold_gate u_g (.clk(clk_a), .en(send), .test_en(1'b0), .gclk(clk_g));
    always_ff @(posedge clk_g) if (!rst_n) data_a <= 8'h5a; else if (req == ack_s) data_a <= d;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) req <= 1'b1; else if (send && req == ack_s) req <= ~req;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {r2, r1} <= '1; else {r2, r1} <= {r1, req};
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) ack <= 1'b0; else ack <= r2;
    always_ff @(posedge clk_b) if (r2 != ack) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule

// Two flops on the free clock open the clock gate of the receiver.
module held_gated_receiver (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                            output logic [7:0] q, output logic o);
    logic req, ack, on, open_b;
    logic [7:0] data;
    hold_sync2 u_on (.clk(clk_b), .rst_n, .d(aux), .q(on));
    always_latch if (!clk_b) open_b = on;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx u_rx (.clk(clk_b & open_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// A clock gate as cell libraries write it.
module hold_gate (input logic clk, en, test_en, output logic gclk);
    logic held;
    always_latch if (clk == 1'b0) held <= en | test_en;
    assign gclk = held & clk;
endmodule

// Clock gates of their own load both registers of the payload. Without WAIT the first one opens for each
// `send`. With LATE the second one opens a clock after the acknowledge.
module hold_gated #(parameter bit WAIT = 1, LATE = 0) (input logic clk_a, clk_b, rst_n, test_en, send,
                                                       input logic [7:0] d, output logic [7:0] q);
    logic clk_ga, clk_gb, req, req_s, ack, ack_s, news, was_news;
    logic [7:0] data_a, data_b;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    assign news = req_s != ack;
    hold_gate u_ga (.clk(clk_a), .en(send && (!WAIT || req == ack_s)), .test_en, .gclk(clk_ga));
    hold_gate u_gb (.clk(clk_b), .en(LATE ? was_news : news), .test_en, .gclk(clk_gb));
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) req <= 1'b0; else if (send && req == ack_s) req <= ~req;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {ack, was_news} <= '0; else {ack, was_news} <= {req_s, news};
    always_ff @(posedge clk_ga) data_a <= d;
    always_ff @(posedge clk_gb) data_b <= data_a;
    assign q = data_b;
endmodule

// Only the gates decide when the payload registers load, or a scan test does.
module held_gated_payload (input logic clk_a, clk_b, rst_n, scan_mode, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    hold_gated u (.test_en(scan_mode), .*);
    assign o = aux;
endmodule

// raw_reset_block with a pin that is named as a test pin.
module held_scan_name (input logic clk_a, clk_b, rst_n, scan_mode, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    raw_reset_block u (.bypass(scan_mode), .*);
endmodule

// Four-phase. The receiver also looks at the raw request, which stays as long as the word.
module held_raw_request (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; end
        else if (!req_a && !a2 && send) begin req_a <= 1'b1; data_a <= d; end
        else if (a2) req_a <= 1'b0;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) {a2, a1} <= '0; else {a2, a1} <= {a1, ack_b};
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; if (r2 && !ack_b && req_a) data_b <= data_a; end
    assign q = data_b;
    assign o = aux;
endmodule

// The first stage stores the inverse and takes the local reset at a clock edge. The others take it at once.
module held_inverted_stage (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                            output logic [7:0] q, output logic o);
    logic rst_b_n, req, ack, r1_n, r2;
    logic [7:0] data, data_b;
    hold_sync2 u_rst (.clk(clk_b), .rst_n, .d(1'b1), .q(rst_b_n));
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    always_ff @(posedge clk_b) if (!rst_b_n) r1_n <= 1'b1; else r1_n <= ~req;
    always_ff @(posedge clk_b or negedge rst_b_n)
        if (!rst_b_n) begin r2 <= 1'b0; ack <= 1'b0; data_b <= '0; end
        else begin r2 <= ~r1_n; if (r2 != ack) begin ack <= r2; data_b <= data; end end
    assign q = data_b;
    assign o = aux;
endmodule

// clk_b reads the entry that it writes itself. Both blocks write their entry in a loop.
module held_own_entry (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic [7:0] data_a [1:0], data_b;
    always_ff @(posedge clk_a) if (!rst_n) for (int i = 0; i < 1; i++) data_a[i] <= '0; else data_a[0] <= d;
    always_ff @(posedge clk_b) for (int i = 1; i < 2; i++) data_a[i] <= d;
    always_ff @(posedge clk_b) data_b <= data_a[1];
    assign {q, o} = {data_b, ^data_a[0]};
endmodule

// The receiver clears the request with a pulse, and waits until the old request has left the synchronizer.
module held_pulse_clear (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic req_a, clear_b, done_b, done_s, turn, r1, r2;
    logic [3:0] age;
    logic [7:0] data_a, data_b;
    hold_sync2 u_done (.clk(clk_a), .rst_n, .d(done_b), .q(done_s));
    wire load = send && turn == done_s;
    always_ff @(posedge clk_a or posedge clear_b) if (clear_b) req_a <= 1'b0; else if (load) req_a <= 1'b1;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin turn <= 1'b0; data_a <= '0; end
        else if (load) begin turn <= ~turn; data_a <= d; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; clear_b <= 1'b1; done_b <= 1'b0; age <= '0; data_b <= '0; end
        else begin
            r1 <= req_a;
            r2 <= r1;
            clear_b <= 1'b0;
            age <= {age[2:0], 1'b1};
            if (r2 && age[3]) begin clear_b <= 1'b1; age <= '0; done_b <= ~done_b; data_b <= data_a; end
        end
    assign q = data_b;
    assign o = aux;
endmodule

// The clock and the reset of each side are fields of one struct, and a generate loop selects the side.
module held_clock_struct (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    typedef struct packed { logic clk, rst_n; } side_t;
    side_t [1:0] side;
    logic [1:0] m, s, level;
    logic [7:0] data_a, data_b;
    assign side = {clk_b, rst_n, clk_a, rst_n};
    for (genvar i = 0; i < 2; i++) begin : g_sync
        always_ff @(posedge side[i].clk or negedge side[i].rst_n)
            if (!side[i].rst_n) {s[i], m[i]} <= 2'b00;
            else {s[i], m[i]} <= {m[i], level[1 - i]};
    end
    always_ff @(posedge side[0].clk or negedge side[0].rst_n)
        if (!side[0].rst_n) begin level[0] <= 1'b0; data_a <= '0; end
        else if (send && level[0] == s[0]) begin level[0] <= ~level[0]; data_a <= d; end
    always_ff @(posedge side[1].clk or negedge side[1].rst_n)
        if (!side[1].rst_n) begin level[1] <= 1'b0; data_b <= '0; end
        else if (s[1] != level[1]) begin level[1] <= s[1]; data_b <= data_a; end
    assign q = data_b;
    assign o = aux;
endmodule

// The receiver stores a bit of each word and applies it to the next one.
module held_next_mode (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, ack, req_s, mode_b;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; mode_b <= 1'b0; data_b <= '0; end
        else if (req_s != ack) begin ack <= req_s; mode_b <= data[0]; data_b <= mode_b ? ~data : data; end
    assign q = data_b;
    assign o = aux;
endmodule

// The receiver computes its next word in a variable of the always block, which is no register.
module held_variable (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic req, ack, req_s;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) ack <= 1'b0; else ack <= req_s;
    always_ff @(posedge clk_b or negedge rst_n) begin
        logic [7:0] word;
        if (!rst_n) data_b <= '0;
        else begin
            word = data_b;
            if (req_s != ack) word = data;
            data_b <= word;
        end
    end
    assign q = data_b;
    assign o = aux;
endmodule

// The pin that selects the reset also sets `quiet`, which has no other reset. So `skip` never becomes 1.
module held_quiet_test (input logic clk_a, clk_b, rst_n, test_mode, scan_rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic arst_n, quiet, skip, req, ack;
    logic [7:0] data;
    assign arst_n = test_mode ? scan_rst_n : rst_n;
    always_ff @(posedge clk_a or posedge test_mode) if (test_mode) quiet <= 1'b1; else quiet <= 1'b0;
    always_ff @(posedge clk_a or negedge arst_n)
        if (!arst_n) skip <= 1'b0; else if (test_mode && !quiet) skip <= 1'b1;
    hold_tx_again u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .again(skip), .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// `unique` says that the state is never the fourth value, so the block is not a latch.
module held_unique_case (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    enum logic [1:0] {IDLE, BUSY, DONE} state, next;
    logic req, ack, ack_s, load;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_comb begin
        load = state == IDLE && send;
        unique case (state)
            IDLE: next = send ? BUSY : IDLE;
            BUSY: next = req == ack_s ? DONE : BUSY;
            DONE: next = IDLE;
        endcase
    end
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin state <= IDLE; req <= 1'b0; data_a <= '0; end
        else begin state <= next; if (load) begin req <= ~req; data_a <= d; end end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// The block writes a field of the struct and reads the other one, which the synchronizer drives.
module held_shared_struct (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    struct packed { logic req, take; } seen;
    logic req, ack;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(seen.req));
    always_comb seen.take = seen.req != ack;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (seen.take) begin ack <= seen.req; data_b <= data; end
    assign q = data_b;
    assign o = aux;
endmodule

// The receiver is an array of instances with dimensions of different sizes.
module held_instance_array (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                            output logic [7:0] q, output logic o);
    logic req, req_s, ack;
    logic [7:0] data;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) ack <= 1'b0; else ack <= req_s;
    hold_lane u_lane [1:0][3:0] (.clk(clk_b), .rst_n, .take(req_s != ack), .data, .q);
    assign o = aux;
endmodule

// The payload enters through a port that names a part of a variable.
module held_port_part (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_port_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data), .ack, .q);
    assign o = aux;
endmodule

module hold_port_rx (input logic clk, rst_n, req, input .data(word[7:0]), output logic ack, output logic [7:0] q);
    logic req_s;
    logic [8:0] word;
    logic [7:0] data_b;
    hold_sync2 u_sync (.clk, .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (req_s != ack) begin ack <= req_s; data_b <= word[7:0]; end
    assign q = data_b;
endmodule

// ── Not held ────────────────────────────────────────────────────────────

module run_port_part (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    hold_tx_again u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .again(aux), .d, .req, .data);
    hold_port_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data), .ack, .q);
    assign o = aux;
endmodule

// A register file with byte enables. The other clock reads the low byte of one word, which can be written again.
module run_byte_lanes (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, r1, r2, r3;
    logic [3:0] addr;
    logic [15:0] data_a [16];
    logic [7:0] data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) {req, addr} <= '0; else begin req <= req ^ send; addr <= addr + 4'd1; end
    always_ff @(posedge clk_a) begin
        if (aux) data_a[addr][7:0] <= d;
        if (send) data_a[addr][15:8] <= d;
    end
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {r3, r2, r1} <= '0; else {r3, r2, r1} <= {r2, r1, req};
    always_ff @(posedge clk_b) if (r2 ^ r3) data_b <= data_a[12][7:0];
    assign q = data_b;
    assign o = aux;
endmodule

// Two synchronizers copy one mode flop, and the receiver also loads while the copies differ.
// A simulation without a model of metastability never shows it.
module run_copies_differ (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic req, ack, req_s, mode, x2, y2;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) mode <= 1'b0; else mode <= aux;
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    hold_sync2 u_x (.clk(clk_b), .rst_n, .d(mode), .q(x2));
    hold_sync2 u_y (.clk(clk_b), .rst_n, .d(mode), .q(y2));
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else begin ack <= req_s; if (req_s != ack || x2 != y2) data_b <= data; end
    assign q = data_b;
    assign o = aux;
endmodule

// The mode pin is synchronized twice. The copies can differ for a clock, and then the request is dropped but captured.
// A simulation without a model of metastability never shows it.
module run_pin_twice (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic req, ack, r2, open, keep, take;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(r2));
    hold_sync2 u_open (.clk(clk_b), .rst_n, .d(aux), .q(open));
    hold_sync2 u_keep (.clk(clk_b), .rst_n, .d(aux), .q(keep));
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin take <= 1'b0; ack <= 1'b0; data_b <= '0; end
        else begin
            take <= r2 != ack && open && !take;
            if (take) data_b <= data;
            if (r2 != ack && (!keep || take)) ack <= r2;
        end
    assign q = data_b;
    assign o = aux;
endmodule

// A synchronizer whose first flop has a clear besides the reset.
module hold_clear_sync (input logic clk, rst_n, clear, d, output logic q);
    logic m;
    wire m_rst_n = rst_n & ~clear;
    always_ff @(posedge clk or negedge m_rst_n) if (!m_rst_n) m <= 1'b0; else m <= d;
    always_ff @(posedge clk or negedge rst_n) if (!rst_n) q <= 1'b0; else q <= m;
endmodule

// Two of them copy one pin. Once the copies differed, the word is also read without a request.
// A simulation without a model of metastability never shows it.
module run_cleared_copies (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic req, ack, r2, x, y, clear, late;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(r2));
    hold_clear_sync u_x (.clk(clk_b), .rst_n, .clear, .d(aux), .q(x));
    hold_clear_sync u_y (.clk(clk_b), .rst_n, .clear, .d(aux), .q(y));
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin clear <= 1'b0; late <= 1'b0; ack <= 1'b0; data_b <= '0; end
        else begin
            clear <= x && y && !clear;
            if (x != y) late <= 1'b1;
            ack <= r2;
            if (late || r2 != ack) data_b <= data;
        end
    assign q = data_b;
    assign o = aux;
endmodule

// The abort pulse clears busy at once, so a word moves up while the pulse lasts.
module run_abort (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                  output logic [7:0] q, output logic o);
    logic req, ack, busy, abort;
    logic [7:0] data;
    wire open_n = rst_n & ~abort;
    always_ff @(posedge clk_a or negedge open_n) if (!open_n) busy <= 1'b0; else busy <= 1'b1;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) abort <= 1'b0; else abort <= aux && !abort;
    hold_tx_again u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .again(abort && !busy), .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// A pin clears a flop of a third clock, and the falling edge of that flop loads the payload again.
module run_third_clear (input logic clk_a, clk_b, clk_c, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, ack, on, on_s, on_q;
    logic [7:0] data;
    always_ff @(posedge clk_c or posedge aux) if (aux) on <= 1'b0; else on <= 1'b1;
    hold_sync2 u_on (.clk(clk_a), .rst_n, .d(on), .q(on_s));
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) on_q <= 1'b0; else on_q <= on_s;
    hold_tx_again u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .again(on_q && !on_s), .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// A pin clears the word at both ends and not the handshake. It is no reset, because it can be a pulse.
module run_flush (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                  output logic [7:0] q, output logic o);
    logic req, ack, ack_s, req_s;
    logic [7:0] data_a, data_b;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) req <= 1'b0; else if (send && req == ack_s) req <= ~req;
    always_ff @(posedge clk_a or posedge aux) if (aux) data_a <= '0; else if (send && req == ack_s) data_a <= d;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) ack <= 1'b0; else ack <= req_s;
    always_ff @(posedge clk_b or posedge aux) if (aux) data_b <= '1; else if (req_s != ack) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule

// The word is loaded with the request, and bit 3 also at other times.
module run_extra_write (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, ack, ack_s;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else begin
            if (send && req == ack_s) begin req <= ~req; data_a <= d; end
            if (aux) data_a[3] <= d[0];
        end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// Of two members of one struct only data_h follows the handshake.
module run_member (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                   output logic [7:0] q, output logic o);
    typedef struct packed {logic [7:0] data_h; logic [7:0] data_a;} word_t;
    word_t tx;
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; tx.data_h <= '0; a1 <= 1'b0; a2 <= 1'b0; end
        else begin
            a1 <= ack_b;
            a2 <= a1;
            if (send && req_a == a2) begin req_a <= ~req_a; tx.data_h <= d; end
        end
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) tx.data_a <= '0; else tx.data_a <= {8{aux}};
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; if (r2 != ack_b) begin ack_b <= r2; data_b <= tx.data_h ^ tx.data_a; end end
    assign q = data_b;
    assign o = aux;
endmodule

// The request leaves one clock after the payload, but the receiver does not synchronize it.
module run_raw_request (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic full, req, ack, ack_s;
    logic [7:0] data_a, data_b;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin full <= 1'b0; req <= 1'b0; data_a <= '0; end
        else begin
            full <= send && !full && !req && !ack_s;
            if (send && !full && !req && !ack_s) data_a <= d;
            if (full) req <= 1'b1; else if (ack_s) req <= 1'b0;
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else begin ack <= req; if (req) data_b <= data_a; end
    assign q = data_b;
    assign o = aux;
endmodule

// Bit 7 toggles on every clock and the others follow the pins. Three synchronizer stages.
module run_toggle_bit (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req_a, r1, r2, r3, ack_b, a1, a2, a3;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; data_a <= '0; a1 <= 1'b0; a2 <= 1'b0; a3 <= 1'b0; end
        else begin
            data_a <= {~data_a[7], d[6:0]};
            a1 <= ack_b; a2 <= a1; a3 <= a2;
            if (send && req_a == a3) req_a <= ~req_a;
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; r3 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; r3 <= r2; if (r3 != ack_b) begin ack_b <= r3; data_b <= data_a; end end
    assign q = data_b;
    assign o = aux;
endmodule

// A pin loads the one-bit payload again through a delay line of 70 flops.
module run_long_delay (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, ack, ack_s, req_s, data_a, data_b;
    logic [69:0] late;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= 1'b0; late <= '0; end
        else begin
            late <= {late[68:0], aux};
            if (send && req == ack_s) begin req <= ~req; data_a <= d[0]; end
            else if (late[69]) data_a <= d[0];
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= 1'b0; end
        else if (req_s != ack) begin ack <= req_s; data_b <= data_a; end
    assign q = {7'b0, data_b};
    assign o = aux;
endmodule

// `armed` does not matter: an input can clear the acknowledge whatever it holds. The trace needs the right one.
module run_muxed_clear (input logic clk_a, clk_b, rst_n, por_n, pick, pin, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, r2, a2, ack, armed;
    logic [7:0] data_a, data_b;
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(r2));
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(a2));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else if (send && !req && !a2) begin req <= 1'b1; data_a <= d; end
        else if (a2) req <= 1'b0;
    always_ff @(posedge clk_b or negedge por_n) if (!por_n) armed <= 1'b0; else armed <= 1'b1;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else begin
            ack <= r2 && (pick ? pin : armed);
            if (r2 && !ack) data_b <= data_a;
        end
    assign q = data_b;
    assign o = aux;
endmodule

// The acknowledge has its reset value 1 as long as `live` is low, which is also how the trace starts.
module run_preset_ack (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, r2, a2, ack, live;
    logic [7:0] data_a, data_b;
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(r2));
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(a2));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else if (send && !req && !a2) begin req <= 1'b1; data_a <= d; end
        else if (a2) req <= 1'b0;
    always_ff @(posedge clk_b) live <= aux;
    always_ff @(posedge clk_b or negedge live) if (!live) ack <= 1'b1; else ack <= r2;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) data_b <= '0; else if (r2) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule

// One pin clears the acknowledge at an edge and the synchronizer at once.
module run_mixed_clear (input logic clk_a, clk_b, rst_n, clr_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, r1, r2, a2, ack;
    logic [7:0] data_a, data_b;
    wire r1_n = rst_n & clr_n;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(a2));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else if (send && !req && !a2) begin req <= 1'b1; data_a <= d; end
        else if (a2) req <= 1'b0;
    always_ff @(posedge clk_b or negedge r1_n) if (!r1_n) r1 <= 1'b0; else r1 <= req;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) r2 <= 1'b0; else r2 <= r1;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else begin
            ack <= clr_n && r2;
            if (r2 && !ack) data_b <= data_a;
        end
    assign q = data_b;
    assign o = aux;
endmodule

// The receiver leaves its reset one edge after one of two pins. Both are active when they are low.
module run_either_reset (input logic clk_a, clk_b, rst_n, por_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic req, r2, ack, on;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a) if (send) req <= ~req;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) data_a <= '0; else if (send) data_a <= d;
    always_ff @(posedge clk_b) on <= rst_n | por_n;
    hold_sync2 u_req (.clk(clk_b), .rst_n(on), .d(req), .q(r2));
    always_ff @(posedge clk_b or negedge on)
        if (!on) begin ack <= 1'b0; data_b <= '0; end
        else if (r2 != ack) begin ack <= r2; data_b <= data_a; end
    assign q = data_b;
    assign o = aux;
endmodule

// Only the falling edge of the reset sets `on`. There is none if the reset is active from the start, and
// without `on` the sender does not wait.
module run_reset_edge (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, ack, a2, on;
    logic [7:0] data_a;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(a2));
    always_ff @(negedge rst_n) on <= 1'b1;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) req <= 1'b0; else if (send && req == a2) req <= ~req;
    always_ff @(posedge clk_a) if (send && (req == a2 || !on)) data_a <= d;
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// A pin sets the level of the reset, so neither pin is a reset by itself, and both keep a value.
module run_reset_level (input logic clk_a, clk_b, rst, level, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic clear_n, req, ack;
    logic [7:0] data;
    assign clear_n = rst ^ level;
    hold_tx_again u_tx (.clk(clk_a), .rst_n(clear_n), .valid(send), .ack, .again(aux), .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n(clear_n), .req, .data, .ack, .q);
    assign o = aux;
endmodule

// Element 0 of the pattern is `aux`: the payload also changes while a request is on its way.
module run_indexed_pattern (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                            output logic [7:0] q, output logic o);
    logic req, ack, a2;
    logic [7:0] data_a;
    wire load = send && req == a2;
    wire [1:0] en = '{0: aux, default: load};
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(a2));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else begin
            if (load) req <= ~req;
            if (en[0]) data_a <= d;
        end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// A variable selects the half of the word that is written.
module run_moving_lane (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, r1, r2, r3;
    logic [15:0] data_a;
    logic [7:0] data_b;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) req <= 1'b0; else req <= req ^ send;
    always_ff @(posedge clk_a) data_a[{aux, 3'b0} +: 8] <= d;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {r3, r2, r1} <= '0; else {r3, r2, r1} <= {r2, r1, req};
    always_ff @(posedge clk_b) if (r2 ^ r3) data_b <= data_a[7:0];
    assign q = data_b;
    assign o = ^data_a[15:8];
endmodule

// In one mode a pin clears both sides at once, but not data_b.
module run_mode_clear (input logic clk_a, clk_b, rst_n, mode, keep, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, ack, req_s;
    logic [7:0] data, data_b;
    wire clear_n = mode ? keep : rst_n;
    hold_tx u_tx (.clk(clk_a), .rst_n(clear_n), .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n(clear_n), .d(req), .q(req_s));
    always_ff @(posedge clk_b or negedge clear_n) if (!clear_n) ack <= 1'b0; else ack <= req_s;
    always_ff @(posedge clk_b) if (req_s != ack) data_b <= data;
    assign q = data_b;
    assign o = aux;
endmodule

// The payload closes the receiver at once, but an edge at the same time still loads it.
module run_closing_word (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic data_a, data_b, live = 1'b1;
    always_ff @(posedge clk_a) data_a <= d[0];
    always_ff @(posedge clk_b or posedge data_a) if (data_a) live <= 1'b0; else live <= send;
    always_ff @(posedge clk_b) if (live) data_b <= data_a;
    assign q = {8{data_b}};
    assign o = aux;
endmodule

// The clock gate of data_a also opens while the receiver still reads the last word.
module run_gated_send (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    hold_gated #(.WAIT(0)) u (.test_en(1'b0), .*);
    assign o = aux;
endmodule

// The clock gate of data_b opens after the acknowledge.
module run_gated_late (input logic clk_a, clk_b, rst_n, scan_mode, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    hold_gated #(.LATE(1)) u (.test_en(scan_mode), .*);
    assign o = aux;
endmodule

// aux opens both clock gates, and its name does not make it a test pin.
module run_gate_bypass (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    hold_gated u (.test_en(aux), .*);
    assign o = aux;
endmodule

// data_a closes the clock gate of the flop that loads it. The latch can still read the 0 when the flop
// loads the 1.
module run_own_gate (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                     output logic [7:0] q, output logic o);
    logic data_a, data_b, on, clk_on;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) data_a <= 1'b0; else if (send) data_a <= 1'b1;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) on <= 1'b0; else on <= ~on;
    hold_gate u_on (.clk(clk_b), .en(on && !data_a), .test_en(1'b0), .gclk(clk_on));
    always_ff @(posedge clk_on or negedge rst_n) if (!rst_n) data_b <= 1'b0; else data_b <= data_a;
    assign q = {8{data_b}};
    assign o = aux;
endmodule

// data_a opens the clock gate. The flop can still read the 0, and only that loads a 1.
module run_own_opening (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic data_a, data_b, on, clk_on;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) data_a <= 1'b0; else if (send) data_a <= 1'b1;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) on <= 1'b0; else on <= ~on;
    hold_gate u_on (.clk(clk_b), .en(on && data_a), .test_en(1'b0), .gclk(clk_on));
    always_ff @(posedge clk_on or negedge rst_n) if (!rst_n) data_b <= 1'b0; else data_b <= !data_a;
    assign q = {8{data_b}};
    assign o = aux;
endmodule

// The gate opens while data_a is 0, and the flop behind it only loads while data_a is 1. No single value of
// data_a does both.
module run_opposite_gate (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic data_a, data_b, on, clk_on;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) data_a <= 1'b0; else if (send) data_a <= 1'b1;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) on <= 1'b0; else on <= ~on;
    hold_gate u_on (.clk(clk_b), .en(!data_a), .test_en(1'b0), .gclk(clk_on));
    always_ff @(posedge clk_on) if (data_a) data_b <= on;
    assign q = {8{data_b}};
    assign o = aux;
endmodule

// Two flops sample one pin, and either can miss its change. A reset branch that leaves them alone does not
// tie them together. One starts the capture, the other lets the sender change the word.
module run_twin_samples #(bit ARMED = 1'b0) (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                                              output logic [7:0] q, output logic o);
    logic up, s1, s2, s3, t1, t2, t3, free, done, arm;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin up <= 1'b0; s2 <= 1'b0; s3 <= 1'b0; t2 <= 1'b0; t3 <= 1'b0; done <= 1'b0; end
        else begin
            up <= 1'b1;
            s1 <= send; s2 <= s1 && up; s3 <= s2;
            t1 <= send; t2 <= t1 && up; t3 <= t2;
            if (s2) done <= 1'b1;
        end
    hold_sync2 u_free (.clk(clk_a), .rst_n, .d(t3), .q(free));
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) arm <= 1'b0; else arm <= free && send;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) data_a <= '0; else if (ARMED ? arm : free) data_a <= d;
    always_ff @(posedge clk_b) if (s2 && !s3 && !done) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule

// `send` passes logic on clk_a, too. That does not tie the flops of clk_b together.
module run_twin_armed (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    run_twin_samples #(.ARMED(1'b1)) u (.*);
endmodule

// `aux` clears both flops. If it ends close to an edge, one of them can take this edge and the other the next.
module run_split_release (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic clk_on, first, second, req, ack;
    logic [7:0] data;
    hold_gate u_on (.clk(clk_a), .en(1'b1), .test_en(1'b0), .gclk(clk_on));
    always_ff @(posedge clk_on or negedge rst_n or posedge aux)
        if (!rst_n) first <= 1'b0; else if (aux) first <= 1'b0; else first <= 1'b1;
    always_ff @(posedge clk_on or negedge rst_n or posedge aux)
        if (!rst_n) second <= 1'b0; else if (aux) second <= 1'b0; else second <= 1'b1;
    hold_tx_again u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .again(first && !second), .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// `send` passes logic before `go`, so it belongs to clk_a, and its copy reads the same value at each edge. Then `go`
// is 1 for a single cycle, and `busy` keeps the word from there on.
module held_start_edge (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic send_q, go, busy, req, ack;
    logic [7:0] data_a;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(o), .q(ack));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin send_q <= 1'b0; go <= 1'b0; busy <= 1'b0; req <= 1'b0; data_a <= '0; end
        else begin
            send_q <= send;
            go <= send && !send_q && !busy;
            if (go) begin req <= ~req; data_a <= d; busy <= 1'b1; end
            else if (req == ack) busy <= 1'b0;
        end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack(o), .q);
endmodule

// The same with `send` in the clock gate of `go`.
module held_start_gate (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic send_q, go, busy, req, ack, clk_go;
    logic [7:0] data_a;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(o), .q(ack));
    hold_gate u_go (.clk(clk_a), .en(send || go), .test_en(1'b0), .gclk(clk_go));
    always_ff @(posedge clk_go or negedge rst_n) if (!rst_n) go <= 1'b0; else go <= !send_q && !busy;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin send_q <= 1'b0; busy <= 1'b0; req <= 1'b0; data_a <= '0; end
        else begin
            send_q <= send;
            if (go) begin req <= ~req; data_a <= d; busy <= 1'b1; end
            else if (req == ack) busy <= 1'b0;
        end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack(o), .q);
endmodule

// The sender withdraws `avail`, and writes later unless it has seen `busy`. The receiver raises `busy` at the edge at
// which it samples `avail`. To fail, each has to miss the change of the other, at edges a period of clk_a apart.
module open_lock (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                  output logic [7:0] q, output logic o);
    logic avail, a1, a2, busy, r1, r2;
    logic [1:0] at_a, at_b;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin avail <= 1'b1; a1 <= 1'b0; a2 <= 1'b0; at_a <= 2'd0; data_a <= '0; end
        else begin
            a1 <= busy; a2 <= a1;
            if (at_a != 0 || send) at_a <= at_a + 1'b1;
            if (at_a == 0) avail <= !send;
            if (at_a == 3) begin avail <= 1'b1; if (!a2) data_a <= d; end
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin busy <= 1'b0; r1 <= 1'b0; r2 <= 1'b0; at_b <= 2'd0; data_b <= '0; end
        else begin
            r1 <= avail; r2 <= r1;
            if (at_b == 0) begin busy <= aux; at_b <= aux; end
            else if (at_b == 1) at_b <= 2'd2;
            else begin busy <= 1'b0; at_b <= 2'd0; if (r2) data_b <= data_a; end
        end
    assign q = data_b;
    assign o = busy;
endmodule

// `other` decides what data_b loads for a 0 in data_a. Its reset is over when the trace starts.
module run_other_reset (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic data_a, data_b, other;
    always_ff @(posedge clk_a) data_a <= send;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) other <= 1'b0; else other <= 1'b1;
    always_ff @(posedge clk_b) data_b <= data_a ? !aux : !other;
    assign q = {8{data_b}};
    assign o = aux;
endmodule

// `done` clears valid_b without a clock. Its branch leaves data_b with what a late second capture has loaded.
module run_kept_word (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic req, req_s, ack, late, done, valid_b;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; late <= 1'b0; done <= 1'b0; end
        else begin ack <= req_s; late <= req_s != ack; done <= late; end
    always_ff @(posedge clk_b or posedge done)
        if (done) valid_b <= 1'b0;
        else if (req_s != ack || late) begin valid_b <= 1'b1; data_b <= data; end
    assign q = data_b;
    assign o = valid_b;
endmodule

// The sender does not wait. A pin that keeps its level sets `quiet`, so the trace cannot start with another value.
module run_quiet_pin (input logic clk_a, clk_b, rst_n, func_n, scan_rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic arst_n, quiet, req;
    logic [7:0] data_a;
    assign arst_n = func_n ? scan_rst_n : rst_n;
    always_ff @(posedge clk_a or negedge func_n) if (!func_n) quiet <= 1'b1; else quiet <= 1'b0;
    always_ff @(posedge clk_a or negedge arst_n)
        if (!arst_n) begin req <= 1'b0; data_a <= '0; end
        else if (quiet ^ send) begin req <= ~req; data_a <= d; end
    hold_rx u_rx (.clk(clk_b), .rst_n(arst_n), .req, .data(data_a), .ack(o), .q);
endmodule

// `ok` has to read the 1 that aux takes from `live` at the same edge. send clears `ok` after that, but data_b still reads
// it.
module run_cleared_twice (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic live, ok;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n or negedge send)
        if (!rst_n) data_a <= '0; else if (!send) data_a <= '0; else data_a <= d;
    always_ff @(posedge clk_b or negedge rst_n or negedge aux)
        if (!rst_n) live <= 1'b0; else if (!aux) live <= 1'b0; else live <= 1'b1;
    always_ff @(posedge clk_b or negedge rst_n or negedge send or posedge aux)
        if (!rst_n) ok <= 1'b0; else if (!send) ok <= 1'b0; else if (aux) ok <= 1'b0; else ok <= live;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) data_b <= '0; else if (ok) data_b <= data_a;
    assign q = data_b;
    assign o = ok;
endmodule

// aux sets `seen` at the edge that it starts, so the request and the word load only if they still read a 0.
// The word is all ones after the reset.
module run_seen_pin (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                     output logic [7:0] q, output logic o);
    logic seen, req;
    logic [7:0] data_a;
    always_ff @(posedge clk_a or posedge aux or negedge rst_n)
        if (!rst_n) seen <= 1'b0; else if (aux) seen <= 1'b1; else seen <= 1'b0;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '1; end
        else if (aux && !seen) begin req <= ~req; data_a <= d; end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack(o), .q);
endmodule

// The sender does not wait. The first word goes out on its own, unless a pin that is active low clears `boot`.
module run_first_word (input logic clk_a, clk_b, rst_n, stop_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic boot, req;
    logic [7:0] data_a;
    always_ff @(posedge clk_a or negedge stop_n or negedge rst_n)
        if (!rst_n) boot <= 1'b1; else if (!stop_n) boot <= 1'b0; else boot <= 1'b0;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else if (boot || send) begin req <= ~req; data_a <= d; end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack(o), .q);
endmodule

// The sender does not wait. aux starts a word while `mode` is 1, and clears `mode` at the same time.
module run_mode_race (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic mode, req;
    logic [7:0] data_a;
    always_ff @(posedge clk_a or posedge aux or negedge rst_n)
        if (!rst_n) mode <= 1'b1; else if (aux) mode <= 1'b0; else mode <= 1'b1;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else if (mode ? aux : send) begin req <= ~req; data_a <= d; end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack(o), .q);
endmodule

// aux sets `busy` at once and stop_n clears it at once. The word loads while `busy` is 0.
module run_set_and_clear (input logic clk_a, clk_b, rst_n, stop_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic busy, r1, r2, r3;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or posedge aux or negedge stop_n or negedge rst_n)
        if (!rst_n) busy <= 1'b0; else if (aux) busy <= 1'b1; else if (!stop_n) busy <= 1'b0;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) data_a <= '0; else if (!busy && send) data_a <= d;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {r3, r2, r1} <= '0; else {r3, r2, r1} <= {r2, r1, busy};
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) data_b <= '0; else if (r2 && !r3) data_b <= data_a;
    assign q = data_b;
    assign o = r3;
endmodule

// `again` changes bit 3 of the payload while the transfer waits.
module run_interface (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    hold_if link ();
    hold_if_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .again(aux), .d, .link(link));
    hold_if_rx u_rx (.clk(clk_b), .rst_n, .link(link), .q);
    assign o = aux;
endmodule

// The leftmost element of the array takes its bit for as long as the request is high.
module run_instance_array (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic req, req_s, ack, take;
    logic [7:0] data;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) ack <= 1'b0; else ack <= req_s;
    assign take = req_s != ack;
    hold_lane u_lane [1:0][3:0] (.clk(clk_b), .rst_n, .take({req_s, {7{take}}}), .data, .q);
    assign o = aux;
endmodule

// The defparam comes after its instance. It makes data_a[0] the word that can change.
module run_defparam (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                     output logic [7:0] q, output logic o);
    logic req, ack, ack_s;
    logic [1:0][7:0] words;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) req <= 1'b0; else if (send && req == ack_s) req <= ~req;
    hold_words u_words (.clk(clk_a), .load(send && req == ack_s), .again(aux), .d, .data_a(words));
    defparam u_words.HELD = 1;
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(words[0]), .ack, .q);
    assign o = ^words[1];
endmodule

// ── Not decided ─────────────────────────────────────────────────────────

// `second` is a copy of `first` that passes a third clock. clk_b sees it before `first` only if a flop
// reads an old value for longer than the clock periods in between.
module open_overtaken (input logic clk_a, clk_b, clk_c, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic first, second, x2, y2, broken, ack_b, ack_s;
    logic [7:0] data_a, data_b;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack_b), .q(ack_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin first <= 1'b0; data_a <= '0; end
        else if (send && first == ack_s) begin first <= ~first; data_a <= d; end
    hold_sync2 u_copy (.clk(clk_c), .rst_n, .d(first), .q(second));
    hold_sync2 u_first (.clk(clk_b), .rst_n, .d(first), .q(x2));
    hold_sync2 u_second (.clk(clk_b), .rst_n, .d(second), .q(y2));
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin broken <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin
            if (x2 == y2) ack_b <= x2;
            if (x2 == ack_b && y2 != ack_b) broken <= 1'b1;
            if (broken || (x2 == y2 && x2 != ack_b)) data_b <= data_a;
        end
    assign q = data_b;
    assign o = aux;
endmodule

// Only an initial value closes `live`, and the reset does not restore it.
module open_initial_value (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic req, ack, live = 1'b0;
    logic [7:0] data;
    always_ff @(posedge clk_a) live <= live && aux;
    hold_tx_again u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .again(live), .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// A flop without a reset can keep the reset from the sender.
module open_blocked_reset (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic keep, req, ack;
    logic [7:0] data;
    always_ff @(posedge clk_a) keep <= aux;
    hold_tx u_tx (.clk(clk_a), .rst_n(rst_n | keep), .valid(send), .ack, .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// The reset stops the divided clock, so the flops on it do not settle while it lasts.
module open_stopped_clock (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic clk_d, req, ack, a1, a2;
    logic [7:0] data_a;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) clk_d <= 1'b0; else clk_d <= ~clk_d;
    always_ff @(posedge clk_d) {a2, a1} <= {a1, ack};
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else if (send && req == a2) begin req <= ~req; data_a <= d; end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// The request follows a pin during the reset. It can fall in the last clock of the reset, and clk_b can still read a 1.
module open_request_start (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic req_a, a1, a2, ack;
    logic [7:0] data_a;
    always_ff @(posedge clk_a) begin
        a1 <= ack;
        a2 <= a1;
        if (!rst_n) req_a <= aux;
        else if (send && req_a == a2) begin req_a <= ~req_a; data_a <= d; end
    end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req(req_a), .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// The payload is loaded while the reset lasts and never again.
module open_strapped (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic req, r2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a) if (!rst_n) data_a <= d;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) req <= 1'b0; else req <= send;
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(r2));
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) data_b <= '0; else if (r2) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule

// The start value of `live` comes from a variable, so the declaration defines nothing.
module open_unknown_start (input logic clk_a, clk_b, send, aux, input logic [7:0] d, output logic [7:0] q, output logic o);
    logic seed;
    logic req = 1'b0, r1 = 1'b0, r2 = 1'b0, a1 = 1'b0, a2 = 1'b0, live = seed;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a) begin
        {a2, a1} <= {a1, r2};
        live <= live && aux;
        if (send && !req && !a2) req <= 1'b1; else if (a2) req <= 1'b0;
        if ((send && !req && !a2) || live) data_a <= d;
    end
    always_ff @(posedge clk_b) begin {r2, r1} <= {r1, req}; if (r2) data_b <= data_a; end
    assign q = data_b;
    assign o = seed;
endmodule

// The receiver decodes a mode in its first clock, and the pin sets that mode until the reset ends.
module open_mode_strap (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    typedef enum logic [1:0] {FIRST, WAIT, TAKE, DONE} state_t;
    state_t state;
    logic mode, req, ack, r2;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(r2));
    always_ff @(posedge clk_a) if (!rst_n) mode <= aux;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin state <= FIRST; ack <= 1'b0; data_b <= '0; end
        else case (state)
            FIRST: state <= mode ? WAIT : DONE;
            WAIT: if (r2 != ack) state <= TAKE;
            TAKE: begin data_b <= data; state <= DONE; end
            default: begin ack <= r2; state <= WAIT; end
        endcase
    assign q = data_b;
    assign o = aux;
endmodule

// A gate in front of the first stage combines two flops into the request.
module open_joined_request (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                            output logic [7:0] q, output logic o);
    logic even, odd, ack, ack_s;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin even <= 1'b0; odd <= 1'b0; data_a <= '0; end
        else if (send && (even ^ odd) == ack_s) begin
            if (aux) odd <= ~odd; else even <= ~even;
            data_a <= d;
        end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req(even ^ odd), .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// A gate behind two flops clears the request. A glitch of the gate would clear it early.
module open_clear_gate (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2, a3;
    logic [7:0] data_a, data_b;
    wire req_rst_n = rst_n & ~(a2 & a3);
    always_ff @(posedge clk_a or negedge req_rst_n) if (!req_rst_n) req_a <= 1'b0; else if (send && !a2 && !a3) req_a <= 1'b1;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin a1 <= 1'b0; a2 <= 1'b0; a3 <= 1'b0; data_a <= '0; end
        else begin a1 <= ack_b; a2 <= a1; a3 <= a2; if (send && !req_a && !a2 && !a3) data_a <= d; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin r1 <= req_a; r2 <= r1; ack_b <= r2; if (r2) data_b <= data_a; end
    assign q = data_b;
    assign o = aux;
endmodule

// Bit 7 of the payload clears the receiver without a clock.
module open_payload_clears (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                            output logic [7:0] q, output logic o);
    logic req, ack, req_s;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) ack <= 1'b0; else ack <= req_s;
    always_ff @(posedge clk_b or posedge data[7]) if (data[7]) data_b <= '0; else if (req_s != ack) data_b <= data;
    assign q = data_b;
    assign o = aux;
endmodule

// `kick` rises and is cleared by `stop` after the same clock edge. The pulse still clears the payload.
module open_short_pulse (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic req, ack, ack_s, go, stop, kick;
    logic [7:0] data_a;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    wire kick_rst_n = rst_n & ~stop;
    wire data_rst_n = rst_n & ~kick;
    always_ff @(posedge clk_a or negedge kick_rst_n) if (!kick_rst_n) kick <= 1'b0; else kick <= go;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; go <= 1'b0; stop <= 1'b0; end
        else begin go <= aux; stop <= go; if (send && req == ack_s) req <= ~req; end
    always_ff @(posedge clk_a or negedge data_rst_n)
        if (!data_rst_n) data_a <= '0; else if (send && req == ack_s) data_a <= d;
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// The acknowledge runs on the inverted clock, so the two edges of clk_b alternate.
module open_half_cycle (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, ack, r1, r2, ack_n;
    logic [7:0] data, data_b;
    wire clk_n = ~clk_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack(ack_n), .d, .req, .data);
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack <= 1'b0; data_b <= '0; end
        else begin r1 <= req; r2 <= r1; ack <= r2; if (ack != ack_n) data_b <= data; end
    always_ff @(posedge clk_n or negedge rst_n) if (!rst_n) ack_n <= 1'b0; else ack_n <= ack;
    assign q = data_b;
    assign o = aux;
endmodule

// The upper half of the payload never waits, and is read only through a word that is too wide to model.
module open_wide_read (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req_a, r1, r2, ack_b, a1, a2;
    logic [7:0] data_a, data_b;
    wire [8195:0] wide = {8192'b0, data_a[7:4]};
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req_a <= 1'b0; a1 <= 1'b0; a2 <= 1'b0; data_a <= '0; end
        else begin
            a1 <= ack_b;
            a2 <= a1;
            data_a[7:4] <= d[7:4];
            if (send && req_a == a2) begin req_a <= ~req_a; data_a[3:0] <= d[3:0]; end
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; r2 <= 1'b0; ack_b <= 1'b0; data_b <= '0; end
        else begin
            r1 <= req_a;
            r2 <= r1;
            if (r2 != ack_b) begin ack_b <= r2; data_b <= {4'($countones(wide)), data_a[3:0]}; end
        end
    assign q = data_b;
    assign o = aux;
endmodule

// A cross-coupled latch decides whether a word is sent. The loop is entered at an operator.
module open_sr_latch (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic req, ack, s, t;
    logic [7:0] data;
    assign s = ~(d[0] | t);
    assign t = ~(d[1] | s);
    hold_tx_again u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .again(!aux ? s : t), .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// The index can point past the table, and nothing defines what is read there.
module open_index (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                   output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    logic [3:0] table_q;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) table_q <= '0; else table_q <= table_q & d[3:0];
    hold_tx_again u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .again(|table_q[{1'b1, aux} +: 2]), .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// The author does not care about the condition while aux is low, so it can be anything.
module open_dont_care (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    hold_tx_again u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .again(aux ? 1'b0 : 1'bx), .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// A cell without RTL can ask for another load. Run with --ignore-unknown-modules.
module open_black_box (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, ack, refill = 1'b0;
    logic [7:0] data;
    vendor_timer u_timer (.clk(clk_a), .tick(refill));
    hold_tx_again u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .again(refill), .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// A function with a loop that is not modelled decides a second load.
module open_function_loop (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    function automatic logic odd(logic [7:0] x);
        odd = 1'b0;
        while (x != 0) begin odd = ~odd; x = x >> 1; end
    endfunction
    hold_tx_again u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .again(odd(d)), .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// A function with a loop reads the payload from its scope.
module open_function_body (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    function automatic logic wide(logic x);
        int i = 0;
        while (i < 8 && !data[i]) i++;
        return x && i > 4;
    endfunction
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx_mode u_rx (.clk(clk_b), .rst_n, .req, .en(1'b1), .mode(1'b1), .clear(wide(aux)), .data, .ack, .q);
    assign o = aux;
endmodule

// One system function reads the result of another that reads the payload.
module open_nested_count (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    wire [3:0] ones = 4'($countones(data));
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx_mode u_rx (.clk(clk_b), .rst_n, .req, .en(1'b1), .mode(1'b1), .clear($onehot(ones)), .data, .ack, .q);
    assign o = aux;
endmodule

// A one-bit payload whose transfer is given up after 8,191 clocks.
module open_long_timeout (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic req, ack, ack_s, req_s, data_a, data_b;
    logic [12:0] count;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= 1'b0; count <= '0; end
        else begin
            count <= req == ack_s ? '0 : count + 13'd1;
            if (send && req == ack_s) begin req <= ~req; data_a <= d[0]; end
            else if (&count) data_a <= d[0];
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= 1'b0; end
        else if (req_s != ack) begin ack <= req_s; data_b <= data_a; end
    assign q = {7'b0, data_b};
    assign o = aux;
endmodule

// The same as run_long_delay with 100 flops.
module open_long_delay (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, ack, ack_s, req_s, data_a, data_b;
    logic [99:0] late;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= 1'b0; late <= '0; end
        else begin
            late <= {late[98:0], aux};
            if (send && req == ack_s) begin req <= ~req; data_a <= d[0]; end
            else if (late[99]) data_a <= d[0];
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= 1'b0; end
        else if (req_s != ack) begin ack <= req_s; data_b <= data_a; end
    assign q = {7'b0, data_b};
    assign o = aux;
endmodule

// The first stage of u_seen samples a pulse that is too short for live. Else the word would never change.
module open_missed_pulse (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic live, seen, asked, ask_a;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_b or posedge aux or negedge rst_n)
        if (!rst_n) live <= 1'b1; else if (aux) live <= 1'b0;
    hold_sync2 u_seen (.clk(clk_b), .rst_n, .d(aux), .q(seen));
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) asked <= 1'b0; else if (seen) asked <= 1'b1;
    hold_sync2 u_ask (.clk(clk_a), .rst_n, .d(asked), .q(ask_a));
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) data_a <= '0; else if (ask_a) data_a <= d;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) data_b <= '0; else if (live) data_b <= data_a;
    assign q = data_b;
    assign o = send;
endmodule

// aux clears the whole receiver, so the search takes it for a reset. The word only changes while it is active.
module open_pin_loads (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic take;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a) if (aux) data_a <= d;
    always_ff @(posedge clk_b or posedge aux)
        if (aux) begin take <= 1'b0; data_b <= '0; end
        else begin take <= ~take; if (take) data_b <= data_a; end
    assign q = data_b;
    assign o = send;
endmodule

// The word changes at an edge of clk_a that comes after stop has closed the receiver at once.
module open_late_change (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic stop, live;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) stop <= 1'b0; else if (send) stop <= 1'b1;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) data_a <= '0; else if (stop) data_a <= d;
    always_ff @(posedge clk_b or posedge stop) if (stop) live <= 1'b0; else live <= 1'b1;
    always_ff @(posedge clk_b) if (live) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule

// `on` is 1 only while aux is and `r1` only while aux is not, so no word is taken. The pin clears them at once, so
// on2 cannot read the old value a cycle later.
module open_cleared_at_once (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                             output logic [7:0] q, output logic o);
    logic req, on, on2, r1, r2;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else begin data_a <= d; if (send) req <= 1'b1; end
    always_ff @(posedge clk_b or negedge rst_n or negedge aux)
        if (!rst_n) on <= 1'b0; else if (!aux) on <= 1'b0; else on <= 1'b1;
    always_ff @(posedge clk_b or negedge rst_n or posedge aux)
        if (!rst_n) r1 <= 1'b0; else if (aux) r1 <= 1'b0; else r1 <= req;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin on2 <= 1'b0; r2 <= 1'b0; data_b <= '0; end
        else begin on2 <= on; r2 <= r1; if (r2 && on2) data_b <= data_a; end
    assign q = data_b;
    assign o = on2;
endmodule

// aux clears r2 at once and `stopped` is 1 only while aux is, so no word is taken. An edge at which `stopped` samples
// the new value of aux is one at which r2 is already cleared.
module open_sampled_at_once (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                             output logic [7:0] q, output logic o);
    logic req, r1, r2, stopped;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n or posedge aux)
        if (!rst_n) req <= 1'b0; else if (aux) req <= 1'b0; else req <= 1'b1;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) data_a <= '0; else if (!req) data_a <= d;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) r1 <= 1'b0; else r1 <= req;
    always_ff @(posedge clk_b or negedge rst_n or posedge aux)
        if (!rst_n) r2 <= 1'b0; else if (aux) r2 <= 1'b0; else r2 <= r1;
    always_ff @(posedge clk_b or negedge rst_n or negedge aux)
        if (!rst_n) stopped <= 1'b0; else if (!aux) stopped <= 1'b0; else stopped <= 1'b1;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) data_b <= '0; else if (r2 && stopped) data_b <= data_a;
    assign q = data_b;
    assign o = send;
endmodule

// aux clears `armed` at once and `quiet_n` at the next edge of clk_b, so no word is taken. A pulse of aux at that edge
// that `armed` misses as its clock is gated is one that it cannot miss as its clear.
module open_missed_clear (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic req, r1, r2, armed, quiet_n, gclk;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else begin data_a <= d; if (send) req <= 1'b1; end
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {r2, r1} <= '0; else {r2, r1} <= {r1, req};
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) quiet_n <= 1'b0; else quiet_n <= ~aux;
    hold_gate u_gate (.clk(clk_b), .en(~quiet_n), .test_en(1'b0), .gclk);
    always_ff @(posedge gclk or negedge rst_n or posedge aux)
        if (!rst_n) armed <= 1'b0; else if (aux) armed <= 1'b0; else armed <= ~aux;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) data_b <= '0; else if (r2 && armed && !quiet_n) data_b <= data_a;
    assign q = data_b;
    assign o = armed;
endmodule

// A flop of clk_a opens the clock gate of the receiver.
module open_foreign_gate (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic open_a, clk_on, req, ack;
    logic [7:0] data;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) open_a <= 1'b0; else open_a <= aux;
    hold_gate u_on (.clk(clk_b), .en(open_a), .test_en(1'b0), .gclk(clk_on));
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx u_rx (.clk(clk_on), .rst_n, .req, .data, .ack, .q);
    assign o = open_a;
endmodule

// The clock gate that `ack` and `full` need for their reset stays closed if `full` starts at 1.
module open_closed_gate (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic req, req_s, ack, full, pop, clk_g;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) pop <= 1'b0; else pop <= aux;
    hold_gate u_g (.clk(clk_b), .en(!full || pop), .test_en(1'b0), .gclk(clk_g));
    always_ff @(posedge clk_g)
        if (!rst_n) begin ack <= 1'b0; full <= 1'b0; end
        else if (req_s != ack) begin ack <= req_s; full <= 1'b1; data_b <= data; end
        else full <= 1'b0;
    assign q = data_b;
    assign o = full;
endmodule

// The divided clock stands still during the reset, which `ack` needs it for.
module open_still_divider (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic req, ack, r1, r2, on, half;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) on <= 1'b0; else on <= 1'b1;
    always_ff @(posedge clk_b) if (on) half <= ~half;
    always_ff @(posedge half or negedge rst_n) if (!rst_n) {r2, r1} <= '0; else {r2, r1} <= {r1, req};
    always_ff @(posedge half) if (!rst_n) ack <= 1'b0; else ack <= r2;
    always_ff @(posedge half) if (r2 != ack) data_b <= data;
    assign q = data_b;
    assign o = aux;
endmodule

// `aux` opens the gate, but it also stops the divider that makes the clock behind it.
module open_paused_divider (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                            output logic [7:0] q, output logic o);
    logic req, ack, r1, r2, half, clk_g;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    always_ff @(posedge clk_b) if (!aux) half <= ~half;
    hold_gate u_g (.clk(half), .en(aux || rst_n), .test_en(1'b0), .gclk(clk_g));
    always_ff @(posedge half or negedge rst_n) if (!rst_n) {r2, r1} <= '0; else {r2, r1} <= {r1, req};
    always_ff @(posedge clk_g) if (!rst_n) ack <= 1'b0; else ack <= r2;
    always_ff @(posedge half) if (r2 != ack) data_b <= data;
    assign q = data_b;
    assign o = aux;
endmodule

// `again` would load a new word, but no edge ever sets it. `aux` only clears it.
module open_dead_clock (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic clk_off, again, req, ack;
    logic [7:0] data;
    hold_gate u_off (.clk(clk_a), .en(1'b0), .test_en(1'b0), .gclk(clk_off));
    always_ff @(posedge clk_off or negedge rst_n or posedge aux)
        if (!rst_n) again <= 1'b0; else if (aux) again <= 1'b0; else again <= 1'b1;
    hold_tx_again u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .again, .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// `open` is high at some edges of clk_b during the reset, but at none of `half`.
module open_gate_of_two (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic req, ack, r1, r2, half, slow, open, news, take, clk_s, clk_g;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    assign open = half || rst_n;
    hold_gate u_s (.clk(clk_b), .en(open), .test_en(1'b0), .gclk(clk_s));
    hold_gate u_g (.clk(half), .en(open), .test_en(1'b0), .gclk(clk_g));
    always_ff @(posedge clk_s) if (!rst_n) slow <= 1'b0; else slow <= aux;
    always_ff @(posedge clk_b) if (!slow || !half) half <= ~half;
    always_ff @(posedge half or negedge rst_n)
        if (!rst_n) {news, r2, r1} <= '0; else {news, r2, r1} <= {r2 != ack && !news && !take, r1, req};
    always_ff @(posedge half) take <= news;
    always_ff @(posedge clk_g) if (!rst_n) ack <= 1'b0; else if (take) ack <= r2;
    always_ff @(posedge half) if (take) data_b <= data;
    assign q = data_b;
    assign o = slow;
endmodule

// `bist` selects the reset, so it keeps its level. At 0 it leaves the gate to `full`, which can start at 1.
module open_select_gate (input logic clk_a, clk_b, rst_n, bist, bist_rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic rst_i, req, req_s, ack, full, pop, clk_g;
    logic [7:0] data, data_b;
    assign rst_i = bist ? bist_rst_n : rst_n;
    hold_tx u_tx (.clk(clk_a), .rst_n(rst_i), .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_req (.clk(clk_b), .rst_n(rst_i), .d(req), .q(req_s));
    always_ff @(posedge clk_b or negedge rst_i) if (!rst_i) pop <= 1'b0; else pop <= aux && full;
    hold_gate u_g (.clk(clk_b), .en(!full || pop || bist), .test_en(1'b0), .gclk(clk_g));
    always_ff @(posedge clk_g)
        if (!rst_i) begin ack <= 1'b0; full <= 1'b0; end
        else if (req_s != ack) begin ack <= req_s; full <= 1'b1; data_b <= data; end
        else full <= 1'b0;
    assign q = data_b;
    assign o = full;
endmodule

// The gate rarely opens during the reset. The payload can load its reset value right before the start,
// and the receiver takes it at once.
module open_rare_load (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, ack, ack_s, r1, r2, load, clk_g;
    logic [11:0] tick;
    logic [7:0] data_a, data_b;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    assign load = send && req == ack_s;
    always_ff @(posedge clk_a) tick <= tick + 12'd1;
    hold_gate u_g (.clk(clk_a), .en(load || &tick), .test_en(1'b0), .gclk(clk_g));
    always_ff @(posedge clk_g) if (!rst_n) data_a <= 8'h5a; else if (load) data_a <= d;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) req <= 1'b1; else if (load) req <= ~req;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {r2, r1} <= '1; else {r2, r1} <= {r1, req};
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) ack <= 1'b0; else ack <= r2;
    always_ff @(posedge clk_b) if (r2 != ack) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule

// The latch follows `send` while the clock is high, so clk_g can rise in between as well.
module open_high_latch (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic open_a, clk_g, req, ack, ack_s;
    logic [7:0] data_a;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always_latch if (clk_a) open_a = send && req == ack_s;
    assign clk_g = clk_a & open_a;
    always_ff @(posedge clk_g or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else begin req <= ~req; data_a <= d; end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// The receiver runs on a gated clock, except the second stage of its synchronizer.
module open_free_stage (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, ack, open_b, clk_g, r1, r2;
    logic [7:0] data, data_b;
    always_latch if (!clk_b) open_b = aux;
    assign clk_g = clk_b & open_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    always_ff @(posedge clk_g or negedge rst_n) if (!rst_n) r1 <= 1'b0; else r1 <= req;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) r2 <= 1'b0; else r2 <= r1;
    always_ff @(posedge clk_g or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (r2 != ack) begin ack <= r2; data_b <= data; end
    assign q = data_b;
    assign o = aux;
endmodule

// The latch of the gate and the flop behind it both sample the first stage.
module open_stage_gate (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, ack, r1, r2, clk_g;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_gate u_g (.clk(clk_b), .en(r1 != r2), .test_en(1'b0), .gclk(clk_g));
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) r1 <= 1'b0; else r1 <= req;
    always_ff @(posedge clk_g or negedge rst_n) if (!rst_n) r2 <= 1'b0; else r2 <= r1;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) ack <= 1'b0; else ack <= r2;
    always_ff @(posedge clk_b) if (r2 != ack) data_b <= data;
    assign q = data_b;
    assign o = aux;
endmodule

// A register of clk_a opens the gate of `flip`, so the two flops that read `flip` can see different values.
module open_gated_flip (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, req_s, ack, wake, flip, clk_g, wait_0, wait_1, seen, todo, want;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) wake <= 1'b0; else wake <= aux;
    hold_gate u_g (.clk(clk_b), .en(wake), .test_en(1'b0), .gclk(clk_g));
    always_ff @(posedge clk_g or negedge rst_n) if (!rst_n) flip <= 1'b0; else flip <= ~flip;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) {wait_1, wait_0} <= '0; else {wait_1, wait_0} <= {2{aux ^ flip}};
    assign want = req_s != seen || todo;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) {seen, todo, ack} <= '0;
        else begin seen <= req_s; todo <= want && wait_0; if (!wait_1) ack <= req_s; end
    always_ff @(posedge clk_b) if (want && !wait_0) data_b <= data;
    assign q = data_b;
    assign o = flip;
endmodule

// The second flop does not copy the first one. It compares it with the acknowledge.
module open_early_compare (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic req, ack, r1, news;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin r1 <= 1'b0; news <= 1'b0; ack <= 1'b0; data_b <= '0; end
        else begin
            r1 <= req;
            news <= (r1 != ack) && !news;
            if (news) begin ack <= ~ack; data_b <= data; end
        end
    assign q = data_b;
    assign o = aux;
endmodule

// The sender loads the word again when it sees the other clock as 1.
module open_clock_as_data (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    hold_tx_again u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .again(clk_b & aux), .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// The function writes its result inside of an expression.
module open_function_result (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                             output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    function automatic logic same(logic x);
        logic copy;
        same = 1'b0;
        copy = (same = x);
    endfunction
    hold_tx_again u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .again(same(aux)), .d, .req, .data);
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// The payload goes through a compound assignment to a concatenation.
module open_carry (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                   output logic [7:0] q, output logic o);
    logic req, ack, req_s, carry;
    logic [7:0] data, data_b, sum;
    hold_tx_free u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_comb begin carry = 1'b0; sum = data; {carry, sum} += 9'd1; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (req_s != ack) begin ack <= req_s; data_b <= sum; end
    assign q = data_b;
    assign o = carry;
endmodule

// An asynchronous control loads the payload for as long as the sender can change it.
module open_follower (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic req, req_s, follow_b;
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else if (!req) begin req <= send; data_a <= d; end
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) follow_b <= 1'b1; else if (req_s) follow_b <= 1'b0;
    always_ff @(posedge clk_b or posedge follow_b) if (follow_b) data_b <= data_a; else data_b <= data_b;
    assign q = data_b;
    assign o = aux;
endmodule

// Each half of the words has a block that writes it at a varying index.
module held_halves (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                    output logic [7:0] q, output logic o);
    logic req, req_s, ack, ack_s;
    logic [7:0] data_a [4], data_b;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    wire load = send && req == ack_s;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) req <= 1'b0; else req <= req ^ load;
    for (genvar i = 0; i < 2; i++) begin : g_half
        always_ff @(posedge clk_a) if (load) data_a[d[1:0]][4 * i +: 4] <= d[4 * i +: 4];
    end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (req_s != ack) begin ack <= req_s; data_b <= data_a[2]; end
    assign q = data_b;
    assign o = aux;
endmodule

// The block of the lower half does not wait for the answer.
module run_halves (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                    output logic [7:0] q, output logic o);
    logic req, req_s, ack, ack_s;
    logic [7:0] data_a [4], data_b;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    wire load = send && req == ack_s;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) req <= 1'b0; else req <= req ^ load;
    for (genvar i = 0; i < 2; i++) begin : g_half
        always_ff @(posedge clk_a) if (i ? load : aux) data_a[d[1:0]][4 * i +: 4] <= d[4 * i +: 4];
    end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (req_s != ack) begin ack <= req_s; data_b <= data_a[2]; end
    assign q = data_b;
    assign o = aux;
endmodule

// Two such blocks, and a capture that reverses the bits.
module open_lanes (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                   output logic [7:0] q, output logic o);
    logic [7:0] data_a [4], data_b;
    for (genvar i = 0; i < 2; ++i) begin : g_lane
        always_ff @(posedge clk_a) if (send) data_a[d[1:0]][4 * i +: 4] <= d[4 * i +: 4];
    end
    always_ff @(posedge clk_b) data_b <= {<<{data_a[d[3:2]]}};
    assign q = data_b;
    assign o = aux;
endmodule

// A second block writes a half of the word that the handshake does not hold.
module open_second_writer (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic req, req_s, ack, ack_s;
    logic [7:0] data_a, data_b;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) req <= 1'b0; else if (send && req == ack_s) req <= ~req;
    always @(posedge clk_a) if (send && req == ack_s) data_a <= d;
    always @(posedge clk_a) if (aux) data_a[7:4] <= d[3:0];
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (req_s != ack) begin ack <= req_s; data_b <= 8'($countones(data_a)); end
    assign q = data_b;
    assign o = aux;
endmodule

// The payload is one bit of a word, and a gate that is not modelled takes it to another bit.
module open_word_gate (input logic clk_a, clk_b, send, aux, d, output logic q, o);
    logic [1:0] data_a;
    logic data_b;
    always_ff @(posedge clk_a) if (send) data_a[0] <= d;
    not u_not (data_a[1], data_a[0]);
    always_ff @(posedge clk_b) data_b <= data_a[1];
    assign q = data_b;
    assign o = aux;
endmodule

// The payload shares its variable with the register that takes it, in a block that is not modelled.
module open_word_break (input logic clk_a, clk_b, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    struct packed {logic [7:0] data_a, data_b;} word;
    always_ff @(posedge clk_a) if (send) word.data_a <= d;
    always_ff @(posedge clk_b)
        for (int i = 0; i < 8; i++) begin if (aux) break; word.data_b[i] <= word.data_a[i]; end
    assign q = word.data_b;
    assign o = aux;
endmodule

// The word changes for either value of `kind`, with other inputs. What `kind` loads is not modelled, so a
// trace cannot tell which.
module open_kind (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                  output logic [7:0] q, output logic o);
    logic [1:0] kind;
    logic req;
    logic [7:0] data_a;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin kind <= 2'd0; req <= 1'b0; data_a <= '0; end
        else begin
            kind <= {1'b0, $onehot0(d)};
            case (kind)
                2'd0: if (send && !aux) data_a <= d;
                2'd1: if (aux && !send) data_a <= d;
                2'd2: if (aux && send) data_a <= d;
                default: ;
            endcase
            if (send) req <= ~req;
        end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack(o), .q);
endmodule

// The payload enters through a port that the receiver could drive, too.
module open_inout (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                   output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    wire [7:0] word = data;
    hold_tx_again u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .again(aux), .d, .req, .data);
    hold_inout_rx u_rx (.clk(clk_b), .rst_n, .req, .word, .ack, .q);
    assign o = aux;
endmodule

module hold_inout_rx (input logic clk, rst_n, req, inout wire [7:0] word, output logic ack, output logic [7:0] q);
    logic req_s;
    logic [7:0] data_b;
    hold_sync2 u_sync (.clk, .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (req_s != ack) begin ack <= req_s; data_b <= word[7:0]; end
    assign q = data_b;
endmodule

// The sender samples `busy` at an event that follows the clock edge.
module open_event (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                   output logic [7:0] q, output logic o);
    logic req, ack, ack_s, busy;
    logic [7:0] data_a;
    event sampled;
    hold_sync2 u_sync (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    always @(posedge clk_a) -> sampled;
    always_ff @(sampled) busy <= req != ack_s;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else if (send && !busy) begin req <= ~req; data_a <= d; end
    hold_rx u_rx (.clk(clk_b), .rst_n, .req, .data(data_a), .ack, .q);
    assign o = aux;
endmodule

// `live` loads the payload at any time until the `initial` block clears it, which is later than the start.
module open_late_initial (input logic clk_a, clk_b, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic req = 1'b0, r1 = 1'b0, r2 = 1'b0, a1 = 1'b0, a2 = 1'b0, live = 1'b1;
    logic [7:0] data_a, data_b;
    initial #100 live = 1'b0;
    always_ff @(posedge clk_a) begin
        {a2, a1} <= {a1, r2};
        live <= live && aux;
        if (send && !req && !a2) req <= 1'b1; else if (a2) req <= 1'b0;
        if ((send && !req && !a2) || live) data_a <= d;
    end
    always_ff @(posedge clk_b) begin {r2, r1} <= {r1, req}; if (r2) data_b <= data_a; end
    assign q = data_b;
    assign o = live;
endmodule

// ── Held, but captured under an unsettled signal ────────────────────────

// The port of open_inout is not modelled, so the capture also depends on `word`.
module raw_inout (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                  output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    wire [7:0] word = data;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_inout_rx u_rx (.clk(clk_b), .rst_n, .req, .word, .ack, .q);
    assign o = aux;
endmodule

// The reset branch of its block does not list the flop that samples the pin.
module raw_unlisted_enable (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                            output logic [7:0] q, output logic o);
    logic req, req_s, ack, en_b;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else begin en_b <= aux; if (en_b && req_s != ack) begin ack <= req_s; data_b <= data; end end
    assign q = data_b;
    assign o = aux;
endmodule

// A synchronized reset clears it at a clock edge.
module raw_cleared_enable (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic req, ack, en_b, rst_b_n;
    logic [7:0] data;
    hold_sync2 u_rst (.clk(clk_b), .rst_n, .d(1'b1), .q(rst_b_n));
    always_ff @(posedge clk_b) if (!rst_b_n) en_b <= 1'b0; else en_b <= ~aux;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx_mode u_rx (.clk(clk_b), .rst_n, .req, .en(en_b), .mode(1'b1), .clear(1'b0), .data, .ack, .q);
    assign o = aux;
endmodule

// The flop that samples the pin is a bit of data_b.
module raw_packed_enable (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic req, req_s, ack;
    logic [7:0] data;
    logic [8:0] data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    wire take = data_b[8] && req_s != ack;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else begin data_b <= {aux, take ? data : data_b[7:0]}; if (take) ack <= req_s; end
    assign q = data_b[7:0];
    assign o = aux;
endmodule

// Two pins, one of them a bit of a vector.
module raw_two_pins (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                     output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx_mode u_rx (.clk(clk_b), .rst_n, .req, .en(aux || d[0]), .mode(1'b1), .clear(1'b0), .data, .ack, .q);
    assign o = aux;
endmodule

// A flop samples the pin once before it gates the capture.
module raw_sampled_enable (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic req, ack, en_b;
    logic [7:0] data;
    always_ff @(posedge clk_b) en_b <= aux;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx_mode u_rx (.clk(clk_b), .rst_n, .req, .en(en_b), .mode(1'b1), .clear(1'b0), .data, .ack, .q);
    assign o = aux;
endmodule

// The flop that samples the pin has a reset. That does not settle it.
module raw_sampled_reset (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic req, ack, en_b;
    logic [7:0] data;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) en_b <= 1'b0; else en_b <= aux;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx_mode u_rx (.clk(clk_b), .rst_n, .req, .en(en_b), .mode(1'b1), .clear(1'b0), .data, .ack, .q);
    assign o = aux;
endmodule

// Neither does the other edge of the clock.
module raw_falling_enable (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                           output logic [7:0] q, output logic o);
    logic req, ack, en_b;
    logic [7:0] data;
    always_ff @(negedge clk_b) en_b <= aux;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx_mode u_rx (.clk(clk_b), .rst_n, .req, .en(en_b), .mode(1'b1), .clear(1'b0), .data, .ack, .q);
    assign o = aux;
endmodule

// Neither does a clear besides the reset.
module raw_sampled_clear (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                          output logic [7:0] q, output logic o);
    logic req, ack, en_b, flush;
    logic [7:0] data;
    wire en_rst_n = rst_n & ~flush;
    always_ff @(posedge clk_b or negedge en_rst_n) if (!en_rst_n) en_b <= 1'b0; else en_b <= aux;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) flush <= 1'b0; else flush <= en_b && !flush;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx_mode u_rx (.clk(clk_b), .rst_n, .req, .en(en_b), .mode(1'b1), .clear(1'b0), .data, .ack, .q);
    assign o = aux;
endmodule

// A mode flop of the sender passes one flop only.
module raw_foreign_mode (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                         output logic [7:0] q, output logic o);
    logic req, ack, mode_a, mode_b;
    logic [7:0] data;
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) mode_a <= 1'b0; else mode_a <= aux;
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) mode_b <= 1'b0; else mode_b <= mode_a;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx_mode u_rx (.clk(clk_b), .rst_n, .req, .en(1'b1), .mode(mode_b), .clear(1'b0), .data, .ack, .q);
    assign o = aux;
endmodule

// The receiver stores a mode with each word and applies it to the next one. The sender does not hold it.
module raw_moving_mode (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic req, ack, req_s, mode_a, mode_b;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_sync (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) mode_a <= 1'b0; else mode_a <= aux;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; mode_b <= 1'b0; data_b <= '0; end
        else if (req_s != ack) begin ack <= req_s; mode_b <= mode_a; data_b <= mode_b ? ~data : data; end
    assign q = data_b;
    assign o = aux;
endmodule

// One flop samples a gate primitive.
module raw_gated_mode (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic req, ack, mode_b;
    logic [7:0] data;
    wire mode;
    and u_mode (mode, aux, d[0]);
    always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) mode_b <= 1'b0; else mode_b <= mode;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx_mode u_rx (.clk(clk_b), .rst_n, .req, .en(1'b1), .mode(mode_b), .clear(1'b0), .data, .ack, .q);
    assign o = aux;
endmodule

// A system function of pins selects how the payload is stored.
module raw_function (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                     output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx_mode u_rx (.clk(clk_b), .rst_n, .req, .en(1'b1), .mode($countones(d) > 4), .clear(1'b0), .data, .ack, .q);
    assign o = aux;
endmodule

// The pin can only keep the synchronized resets from the flops.
module raw_reset_block (input logic clk_a, clk_b, rst_n, bypass, send, aux, input logic [7:0] d,
                        output logic [7:0] q, output logic o);
    logic sync_a, sync_b, req, r2, a2;
    logic [7:0] data_a, data_b;
    wire rst_a_n = sync_a | bypass, rst_b_n = sync_b | bypass;
    hold_sync2 u_rst_a (.clk(clk_a), .rst_n, .d(1'b1), .q(sync_a));
    hold_sync2 u_rst_b (.clk(clk_b), .rst_n, .d(1'b1), .q(sync_b));
    hold_sync2 u_req (.clk(clk_b), .rst_n(rst_b_n), .d(req), .q(r2));
    hold_sync2 u_ack (.clk(clk_a), .rst_n(rst_a_n), .d(r2), .q(a2));
    always_ff @(posedge clk_a or negedge rst_a_n)
        if (!rst_a_n) begin req <= 1'b0; data_a <= '0; end
        else if (send && !req && !a2) begin req <= 1'b1; data_a <= d; end
        else if (a2) req <= 1'b0;
    always_ff @(posedge clk_b or negedge rst_b_n) if (!rst_b_n) data_b <= '0; else if (r2) data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule

// The clock gates of data_b and of the acknowledge sample a pin on their own.
module raw_two_gates (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic clk_ack, clk_get, req, req_s, ack;
    logic [7:0] data, data_b;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    hold_gate u_ack (.clk(clk_b), .en(aux), .test_en(1'b0), .gclk(clk_ack));
    hold_gate u_get (.clk(clk_b), .en(aux && req_s != ack), .test_en(1'b0), .gclk(clk_get));
    always_ff @(posedge clk_ack or negedge rst_n) if (!rst_n) ack <= 1'b0; else ack <= req_s;
    always_ff @(posedge clk_get) data_b <= data;
    assign q = data_b;
    assign o = aux;
endmodule

// One flop samples a pin and gates the clock of the receiver.
module raw_gate_pin (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                     output logic [7:0] q, output logic o);
    logic req, ack, open_b;
    logic [7:0] data;
    always_ff @(negedge clk_b or negedge rst_n) if (!rst_n) open_b <= 1'b0; else open_b <= aux;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx u_rx (.clk(clk_b & open_b), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// A pin gates the clock of the receiver, without a latch.
module raw_open_gate (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                      output logic [7:0] q, output logic o);
    logic req, ack;
    logic [7:0] data;
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_rx u_rx (.clk(clk_b & aux), .rst_n, .req, .data, .ack, .q);
    assign o = aux;
endmodule

// One latch samples the pin for all the flops of the receiver, and for a second gate that loads data_b.
module raw_gate_chain (input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
                       output logic [7:0] q, output logic o);
    logic clk_on, clk_get, req, req_s, ack;
    logic [7:0] data, data_b;
    hold_gate u_on (.clk(clk_b), .en(aux), .test_en(1'b0), .gclk(clk_on));
    hold_gate u_get (.clk(clk_on), .en(req_s != ack), .test_en(1'b0), .gclk(clk_get));
    hold_tx u_tx (.clk(clk_a), .rst_n, .valid(send), .ack, .d, .req, .data);
    hold_sync2 u_req (.clk(clk_on), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_on or negedge rst_n) if (!rst_n) ack <= 1'b0; else ack <= req_s;
    always_ff @(posedge clk_get) data_b <= data;
    assign q = data_b;
    assign o = aux;
endmodule

// ── No transfer ─────────────────────────────────────────────────────────

// The payload is captured on every clock, so there is no condition to judge.
module plain_unnamed_reset (input logic clk_a, clk_b, pok, send, aux, input logic [7:0] d,
                            output logic [7:0] q, output logic o);
    logic [7:0] data_a, data_b;
    always_ff @(posedge clk_a or negedge pok) if (!pok) data_a <= '0; else data_a <= d;
    always_ff @(posedge clk_b or negedge pok) if (!pok) data_b <= '0; else data_b <= data_a;
    assign q = data_b;
    assign o = aux;
endmodule
