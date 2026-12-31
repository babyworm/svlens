// One step per active edge after four common reset steps.
module monitor(input wire clk, send, ready, d);
    localparam integer N = `LENGTH;
    localparam [N-1:0] launch = `SCHEDULE;
    (* anyconst *) reg [$clog2(N)-1:0] first;
    reg [$clog2(N)-1:0] pos = 0;
    reg [2:0] boot = 0;
    wire active = boot == 4;
    always @* assume(first < N);
    always @(posedge clk)
        if (!active) begin
            pos <= first;
            boot <= boot + 1;
        end else pos <= pos == N - 1 ? 0 : pos + 1;

    wire [N-1:0] edge_order = launch >> pos;
    wire a = !active || edge_order[0];
    wire b = !active || !edge_order[0];
    reg ga, gb;
    always @* if (!clk) begin ga = a; gb = b; end
    wire accept, take, tx, rx, ack;
    staged #(.Early(`EARLY)) dut (
        .clk_a(clk & ga), .clk_b(clk & gb), .rst_n(active),
        .send(send), .ready(ready || `ALWAYS_READY), .d(d),
        .accept(accept), .take(take), .data_a(tx), .data_b(rx), .ack(ack)
    );

    reg outstanding = 0, expected = 0, captured = 0;
    reg took_offer = 0;
    reg dirty = 0, previous = 0;
    always @(posedge clk) if (active) begin
        // Detect every change, including a pulse that returns to its old value.
        previous <= tx;
        dirty <= !b && (dirty || tx != previous);
        captured <= b && take;
        took_offer <= b && take && outstanding;
        if (a && accept) begin
            outstanding <= 1;
            expected <= d;
        end
        if (b && take) outstanding <= 0;
        // A spurious consume or a stale 1 alone is not a traffic witness.
        cover(took_offer && expected && rx);
`ifdef DELIVERY
        if (a && accept) assert(!outstanding);
        if (b && take) assert(outstanding);
        if (captured) assert(rx == expected);
`else
        if (b && take) assert(!dirty && tx == previous);
`endif
    end
endmodule
