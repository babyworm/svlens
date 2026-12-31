// The 446 ordinary D pins are checked against their extracted reset values.
module power_step #(parameter integer SIDE = 1) (
    input [445:0] q,
    input [7:0] ping_q,
    input [SIDE-1:0] side,
    input power_we, alert_we,
    output [445:0] d,
    output [7:0] ping_d,
    output [2:0] req,
    output hint, esc,
    output [3:0] ping,
    output ping_ok, ping_next_ok, quiet
);
    power controls (.*);
    // Both InitSt and the terminal FsmErrorSt inhibit ping requests.
    assign ping_ok = ping_q == 8'hf8 || ping_q == 8'h1f;
    assign ping_next_ok = ping_d == 8'hf8 || ping_d == 8'h1f;
    assign quiet = !(|{req, hint, esc, ping});
endmodule

// The PWR progress lemma below permits at most one cold strap edge.
module selector_step (
    input [4:0] state,
    input sampled, hold, pad, root_rst, scan_rst,
    input [3:0] dft, debug, scan,
    input [1:0] q,
    output rst_n, alias_error, strap, continuous,
    output [1:0] updated,
    output [25:0] loads, next_loads,
    output start_ok, inv, next_ok
);
    postreset_check taps (.*);
    assign start_ok = !alias_error && (root_rst || (updated == 0 && next_loads == 0));
    assign inv = state <= 8 && (state <= 5 ? q == 0 : q != 2);
    assign next_ok = (state < 5 ? updated == 0 : updated != 2) &&
                     loads[12:0] == 0 && next_loads[12:0] == 0;
endmodule

// Only the power state, cause and two NDM samples carry history.
// All other controller state, including the MAIN filters, stays free.
module receiver_step (
    input [4:0] ps,
    input [1:0] cause, on, off,
    input armed, first, cpu1, cpu2, ndm1, ndm2, ongoing, ip, low, status,
    input en1, en2, or1, or2, gate1, gate2, ndm, hint, io, io_div2, io_div4, usb,
    input req_pwrup_i, ack_pwrdn_i, main_pd_ni, clear_ndm,
    input [2:0] reset_reqs_i,
    input [3:0] pwr_rst_i,
    input otp_done_i, otp_idle_i, lc_done, lc_idle_i, flash_idle_i,
    input rom_ctrl_done_i, rom_ctrl_good_i, reg_we, reg_error, cpu_regwen_qs, cpu_up,
    input [5:0] reg_addr,
    input [31:0] reg_wdata,
    output [4:0] ps_d,
    output [1:0] cause_d,
    output capture, dump, power_progress, inv, next_inv
);
    wire [1:0] on_d, off_d;
    wire armed_d, first_d, cpu1_d, cpu2_d, ndm1_d, ndm2_d, ongoing_d;
    wire ip_d, low_d, status_d, en1_d, en2_d, or1_d, or2_d, gate1_d, gate2_d;
    dut receiver (.*);

    assign power_progress = ps > 8 || (ps <= ps_d && ps_d <= 8 && (ps != 5 || ps_d == 6));

    function automatic valid(input [4:0] state, input [1:0] reason, input n1, n2);
        valid = state <= 8 && (reason == 3 || (reason == 0 && state >= 7)) &&
                (state == 0 || !n1) && (state <= 1 || !n2);
    endfunction
    assign inv = valid(ps, cause, ndm1, ndm2);
    assign next_inv = valid(ps_d, cause_d, !clear_ndm && ndm1_d, !clear_ndm && ndm2_d);
endmodule
