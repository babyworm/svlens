// One abstract step can pass either local clock, both, or neither.
// No functional register is initialized here. Only the monitors start at zero.
module reconnect (
    input wire clk, usb_tick, sys_tick, vbus,
    input wire clear, link_reset_o,
    input wire [6:0] address_q,
    input wire [4:0] sync1_q, sync2_q, delay_q,
    input wire [`FREE_BITS-1:0] free_bits,
    output reg first_q, second_q, power_q,
    output reg [5:0] history_q,
    output reg [2:0] link_q, status1_q, status2_q,
    output wire [2:0] link_d,
    output wire relations, prefix_ok, invariant, late, changed
);
    wire first_d, second_d, power_d, override_en_d;
    wire [5:0] history_d;
    dut cone (
        .reg_we(1'b0), .override_en_q(1'b0), .override_en_d(override_en_d),
        .cio_sense_i(vbus), .clear(clear), .link_reset_o(link_reset_o),
        .address_q(address_q), .sync1_q(sync1_q), .sync2_q(sync2_q), .delay_q(delay_q),
        .free_bits(free_bits),
        .first_q(first_q), .first_d(first_d), .second_q(second_q), .second_d(second_d),
        .power_q(power_q), .power_d(power_d), .history_q(history_q), .history_d(history_d),
        .link_q(link_q), .link_d(link_d)
    );

    // Check these short equations on the extracted D pins before using
    // them to replay traces. The other controller inputs remain free.
    assign relations = !override_en_d && first_d == vbus && second_d == first_q &&
                       history_d == {history_q[4:0], second_q} &&
                       power_d == ((&history_d) || ((|history_d) && power_q)) &&
                       link_d <= 5 && (power_q || link_d == 0) &&
                       (!power_q || link_q > 5 || link_d != 0) &&
                       (!power_q || link_q != 0 || link_d == 1);

    reg seen = 0, dirty = 0;
    wire change = usb_tick && link_q != link_d;
    assign late = sys_tick && seen && (dirty || change);
    assign changed = sys_tick && seen && status1_q != link_q;
    always @(posedge clk) begin
        dirty <= (!sys_tick && dirty) || change;
        if (usb_tick) begin
            first_q <= first_d;
            second_q <= second_d;
            history_q <= history_d;
            power_q <= power_d;
            link_q <= link_d;
        end
        if (sys_tick) begin
            seen <= 1;
            status1_q <= link_q;
            status2_q <= status1_q;
        end
    end

    // The observation count stops once the guaranteed interval expires.
    // Low on USB samples 1..6, high on 7..12, free thereafter.
    reg [4:0] n = 0;
    assign prefix_ok = !usb_tick || n >= 12 || vbus == (n >= 6);
    wire rising = usb_tick && n == 14;
    wire zero_window = n >= 9 && n <= 14;
    wire live_window = n >= 15 && n <= 20;
    reg due = 0, sampled_zero = 0;
    always @(posedge clk) begin
        if (usb_tick && n < 21)
            n <= n + 1;
        if (sys_tick)
            sampled_zero <= zero_window;
        due <= !sys_tick && (due || (rising && seen));
    end

    wire [7:0] samples = {history_q, second_q, first_q};
    wire [7:0] known;
    for (genvar i = 0; i < 8; i++) begin : input_history
        assign known[i] = n <= i || n > i+12 || samples[i] == (n > i+6);
    end
    assign invariant = n <= 21 && (&known) &&
        (n < 8 || n >= 14 || !power_q) &&
        (n < 14 || n >= 20 || power_q) &&
        (!zero_window || link_q == 0) &&
        (n != 15 || link_q == 1) &&
        (!live_window || (link_q != 0 && link_q <= 5)) &&
        (!due || (dirty && seen)) && (!sampled_zero || (seen && status1_q == 0)) &&
        (!sys_tick || !(due || (rising && seen)) || late) &&
        (!sys_tick || !sampled_zero || !live_window || changed);
endmodule
