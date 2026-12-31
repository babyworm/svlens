// One step per USB edge. The ingress proofs fix the line configuration
// and reset detector. Quiescent TX is an additional local assumption.
module timing (
    input wire clk, vbus,
    input wire [`FREE_BITS-1:0] free_bits,
    output reg [2:0] link_q,
    output wire [2:0] link_d,
    output reg [11:0] symbols_q, timer_q,
    output reg [5:0] ns_q,
    output reg [1:0] idle_q,
    output wire jjj, tick, startup, ready, divider, counting, advance, expired, suspended, hold,
    output wire pre_suspend, established, preserved
);
    wire dp = 1, dn = 0, pad = 1, pinflip = 0, diff = 0, tx = 0, rx_reset = 0, override_en = 0;
    wire [1:0] detector = 0;
    reg [3:0] io1_q, io2_q;
    reg [5:0] history_q;
    reg power_q;
    reg [2:0] line_q;
    reg [1:0] phase_q;
    wire [3:0] io1_d, io2_d;
    wire [5:0] history_d, ns_d;
    wire power_d;
    wire [2:0] line_d;
    wire [1:0] phase_d, idle_d;
    wire [11:0] symbols_d, timer_d;
    timing_dut dut (.*);
    always @(posedge clk) begin
        io1_q <= io1_d;
        io2_q <= io2_d;
        history_q <= history_d;
        power_q <= power_d;
        line_q <= line_d;
        phase_q <= phase_d;
        symbols_q <= symbols_d;
        ns_q <= ns_d;
        timer_q <= timer_d;
        idle_q <= idle_d;
        link_q <= link_d;
    end

    wire trained = io1_q[3:1] == 5 && io2_q[3:1] == 5 && line_q == 2 && symbols_q[5:0] == 6'b101010;
    wire trained_d = io1_d[3:1] == 5 && io2_d[3:1] == 5 && line_d == 2 && symbols_d[5:0] == 6'b101010;
    wire full = trained && io1_q[0] && io2_q[0] && (&history_q) && power_q;
    wire full_d = trained_d && io1_d[0] && io2_d[0] && (&history_d) && power_d;

    // ns_cnt uses an inclusive 0..48 cycle. The inactivity count tests
    // 3000 before incrementing, so the transition consumes tick 3001.
    assign divider = (ns_q > 48) || (tick == (ns_q == 48) && ns_d == (tick ? 0 : ns_q + 1));
    assign startup = (link_q == (ns_q >= 9)) && (link_d == (ns_q >= 8));
    assign counting = full && link_q == 1 && idle_q == 1 && timer_q <= 3000 && ns_q <= 48;
    assign ready = counting && ns_q == 20 && timer_q == 0;
    assign expired = timer_q == 3000 && tick;
    assign advance = full_d && jjj && (expired ? link_d == 2 :
        (link_d == 1 && idle_d == 1 && timer_d == timer_q + tick));
    assign suspended = full && link_q == 2;
    assign hold = full_d && link_d == 2;

    // With arbitrary VBUS the only two-bit return from suspended would
    // require losing J while still powered. Keep the detector history.
    assign pre_suspend = link_q <= 1 && link_d <= 1;
    assign established = trained && link_q <= 2;
    assign preserved = trained_d && jjj && link_d <= 2 && !(link_q == 2 && link_d == 1)
                       && !(link_q == 0 && link_d == 2);
endmodule
