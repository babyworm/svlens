// A single-edge cut. The live data may arbitrarily depend on intr_o.
// completed_i is the common local result when the phase counter is set.
module hold_flash #(
    parameter bit EARLY = 1'b0
) (
    input logic clk_timer, clk_flash, rst_timer_n, rst_flash_n,
    input logic timer_next, advance, request, blocked,
    input logic [63:0] live_low_i, live_high_i, completed_i,
    output logic [63:0] mask_q
);
    logic intr_o, cnt;
    logic [63:0] live, selected;
    always_ff @(posedge clk_timer or negedge rst_timer_n)
        if (!rst_timer_n) intr_o <= 1'b0;
        else intr_o <= timer_next;

    always_ff @(posedge clk_flash or negedge rst_flash_n)
        if (!rst_flash_n) cnt <= 1'b0;
        else if (advance) cnt <= ~cnt;

    assign live = intr_o ? live_high_i : live_low_i;
    assign selected = cnt ? completed_i : live;
    always_ff @(posedge clk_flash or negedge rst_flash_n)
        if (!rst_flash_n) mask_q <= '0;
        else if (!blocked && request && (cnt || EARLY)) mask_q <= selected;
endmodule
