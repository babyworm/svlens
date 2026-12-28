// Copyright lowRISC contributors.
// SPDX-License-Identifier: Apache-2.0
// Reduced from OpenTitan ed044fc. See README.md for cut boundaries.
module usb_startup (
`ifdef ORACLE
    input logic step_clk, usb_tick, sys_tick,
    output logic [2:0] link_state_q, stage1,
    output logic [5:0] history_q,
    output logic changed_capture, known_capture, late_capture,
`else
    input logic usb_clk, sys_clk,
`ifndef DIRECT
    input logic usb_run, sys_run,
`endif
`endif
    input logic usb_reset_n, sys_reset_n, vbus,
    input logic bus_reset, inactive, active, sof,
    output logic [2:0] stage2
);
`ifdef ORACLE
    // One step represents exactly the passed edges indicated by the two ticks.
    wire usb_edge = step_clk, sys_edge = step_clk;
    logic sampled, dirty;
    // Noncoincident edges let us compare every intermediate source value
    // with the last sample, even when the source later returns to it.
    always_ff @(posedge step_clk or negedge sys_reset_n) begin
        if (!sys_reset_n) begin
            sampled <= 0;
            dirty <= 0;
        end else if (sys_tick) begin
            sampled <= 1;
            dirty <= 0;
        end else if (sampled && link_state_q != stage1) dirty <= 1;
    end
    assign known_capture = sys_tick && sampled;
    assign changed_capture = known_capture && (link_state_q != stage1);
    assign late_capture = known_capture && (dirty || link_state_q != stage1);
`else
    logic [2:0] link_state_q, stage1;
    logic [5:0] history_q;
`ifdef DIRECT
    wire usb_edge = usb_clk, sys_edge = sys_clk;
`else
    logic usb_held, sys_held;
    always_latch if (!usb_clk) usb_held <= usb_run;
    always_latch if (!sys_clk) sys_held <= sys_run;
    wire usb_edge = usb_clk & usb_held;
    wire sys_edge = sys_clk & sys_held;
`endif
`endif
    logic first_q, second_q, power_q;
    wire [5:0] history_d = {history_q[4:0], second_q};

    always_ff @(posedge usb_edge or negedge usb_reset_n) begin
        if (!usb_reset_n) begin
            first_q <= 0;
            second_q <= 0;
            history_q <= 0;
            power_q <= 0;
            link_state_q <= 0;
        end else
`ifdef ORACLE
        if (usb_tick)
`endif
        begin
            first_q <= vbus;
            second_q <= first_q;
            history_q <= history_d;
            if (&history_d || !(|history_d)) power_q <= second_q;
            if (!power_q) link_state_q <= 0;
            else case (link_state_q)
                0: link_state_q <= 1;
                1: link_state_q <= bus_reset ? 5 : inactive ? 2 : 1;
                2: link_state_q <= bus_reset ? 5 : active ? 1 : 2;
                3: link_state_q <= inactive ? 4 : bus_reset ? 5 : 3;
                4: link_state_q <= bus_reset ? 5 : active ? 3 : 4;
                5: link_state_q <= inactive ? 4 : sof ? 3 : 5;
                default: link_state_q <= 0;
            endcase
        end
    end

    always_ff @(posedge sys_edge or negedge sys_reset_n) begin
        if (!sys_reset_n) begin
            stage1 <= 0;
            stage2 <= 0;
        end else
`ifdef ORACLE
        if (sys_tick)
`endif
        begin
            stage1 <= link_state_q;
            stage2 <= stage1;
        end
    end
endmodule
