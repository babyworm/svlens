// Control window of the Earlgrey CPU dump capture. dut is generated from RTL.
module cpu_window #(
    parameter bit KEEP_MAIN = 0,
    parameter bit QUIET_NDM = 0
) (
    input logic clk_b, main_open_i, ndm_i, gate1,
    input logic hint, io, io_div2, io_div4, usb,
    input logic req_pwrup_i, ack_pwrdn_i, main_pd_ni,
    input logic [2:0] reset_reqs_i,
    input logic [3:0] pwr_rst_i,
    input logic otp_done_i, otp_idle_i, lc_done, lc_idle_i, flash_idle_i,
    input logic rom_ctrl_done_i, rom_ctrl_good_i,
    input logic reg_we, reg_error, cpu_regwen_qs, cpu_up,
    input logic [5:0] reg_addr,
    input logic [31:0] reg_wdata,
`ifndef ORACLE
    input logic clk_a, rst_n, din,
    output logic slots,
`endif
    output wire capture
);
`ifdef ORACLE
    // One shared reset step, followed by uninterrupted local IO_DIV4 ticks.
    reg rst_n = 0;
    always @(posedge clk_b) rst_n <= 1;
`else
    // This single bit demonstrates CDC reporting only.
    logic tx;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) tx <= 0;
        else tx <= din;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) slots <= 0;
        else if (capture) slots <= tx;
`endif
    wire gate2 = rst_n && (KEEP_MAIN || main_open_i);
    wire ndm = !QUIET_NDM && ndm_i;
    // The second-stage MAIN gate output is the boundary. Its producer
    // and first stage have no effect on the retained next states.
    wire gate1_d, gate2_d, dump;
    logic [4:0] ps;
    wire [4:0] ps_d;
    logic [1:0] cause, on, off;
    wire [1:0] cause_d, on_d, off_d;
    logic armed, first, cpu1, cpu2, ongoing, ip, low, status;
    wire armed_d, first_d, cpu1_d, cpu2_d, ongoing_d, ip_d, low_d, status_d;
    logic en1, en2, or1, or2, ndm1, ndm2;
    wire en1_d, en2_d, or1_d, or2_d, ndm1_d, ndm2_d;
    dut cone (.*);

    (* keep *) wire ready = ps == 8 && cause == 0 && status && !low && armed && !first;
    always_ff @(posedge clk_b or negedge rst_n) begin
        if (!rst_n) begin
            ps <= 0;
            cause <= 3;
            low <= 1;
            first <= 1;
            armed <= 0;
            cpu1 <= 0;
            cpu2 <= 0;
            ongoing <= 0;
            ip <= 0;
            status <= 0;
            on <= 0;
            off <= 0;
            en1 <= 0;
            en2 <= 0;
            or1 <= 0;
            or2 <= 0;
            ndm1 <= 0;
            ndm2 <= 0;
        end else begin
            ps <= ps_d;
            cause <= cause_d;
            low <= low_d;
            first <= first_d;
            armed <= armed_d;
            cpu1 <= cpu1_d;
            cpu2 <= cpu2_d;
            ongoing <= ongoing_d;
            ip <= ip_d;
            status <= status_d;
            on <= on_d;
            off <= off_d;
            en1 <= en1_d;
            en2 <= en2_d;
            or1 <= or1_d;
            or2 <= or2_d;
            ndm1 <= ndm1_d;
            ndm2 <= ndm2_d;
        end
    end
endmodule
