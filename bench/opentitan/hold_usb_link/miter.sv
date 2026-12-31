// One symbolic step can advance either clock, both clocks, or neither.
// All extracted FFs have a checked zero asynchronous load.
module miter (
    input wire clk, sys_tick, usb_tick,
    input wire reg_we, cio_sense_i, clear, link_reset_o,
    input wire [`FREE_BITS-1:0] free_bits,
    output reg [6:0] address_q,
    output wire [6:0] address_d,
    output reg [2:0] link_q, status1_q, status2_q,
    output wire changed_capture, late_capture,
    output reg [4:0] sync1_q, sync2_q, delay_q,
    output wire pulse, exact, quiet, quiet_d, detached, detached_d, disconnect_seen
);
    reg override_en_q, first_q, second_q, power_q;
    reg [5:0] history_q;
    wire override_en_d, first_d, second_d, power_d;
    wire [5:0] history_d;
    wire [2:0] link_d;
    wire [4:0] sync1_d, sync2_d, delay_d;
    link_dut dut (.*);

    // The checked Q-to-D aliases map link bits onto status bits 13:11.
    // A simultaneous change is late even though FF1 samples the old value.
    reg sampled, dirty;
    wire change = usb_tick && (link_q != link_d);
    assign late_capture = sys_tick && sampled && (dirty || change);
    assign changed_capture = sys_tick && sampled && (link_q != status1_q);

    always @(posedge clk) begin
        dirty <= (!sys_tick && dirty) || change;
        if (sys_tick) begin
            sampled <= 1'b1;
            status1_q <= link_q;
            status2_q <= status1_q;
            address_q <= address_d;
            override_en_q <= override_en_d;
            sync1_q <= sync1_d;
            sync2_q <= sync2_d;
            delay_q <= delay_d;
        end
        if (usb_tick) begin
            first_q <= first_d;
            second_q <= second_d;
            history_q <= history_d;
            power_q <= power_d;
            link_q <= link_d;
        end
    end

    // Only the reset event in bit 3 can change the returned reset pulse.
    assign exact = pulse == (sync2_q[3] && !delay_q[3]);
    assign disconnect_seen = sync2_q[4] && delay_q[4] && quiet;
    assign quiet = !(sync1_q[3] || sync2_q[3] || delay_q[3]);
    assign quiet_d = !(sync1_d[3] || sync2_d[3] || delay_d[3]);
    assign detached = !({override_en_q, first_q, second_q, history_q, power_q, link_q});
    assign detached_d = !({override_en_d, first_d, second_d, history_d, power_d, link_d});
endmodule
