// Test 76: Unproven "gray" bus must stay CAUTION (Ac_cdc04).
// Negative pair for fixtures 37/50: same concat-LHS 2-FF sync chain,
// but the source update is `rgray <= rgray ^ r_increment` with an
// arbitrary 4-bit increment, so several bits can change at once and
// the gray encoding is NOT proven by structure. The signal name
// alone must not suppress the caution.
//
// Expected: 0 violations, 1 caution (Ac_cdc04), 0 INFO, 1 crossing.

module unproven_gray_bus_caution (
    input  wire       wclk,
    input  wire       rclk,
    input  wire       rst_n,
    input  wire [3:0] r_increment
);

    reg [3:0] rgray;
    reg [3:0] rgray_cross, wr_rgray;

    always @(posedge rclk or negedge rst_n) begin
        if (!rst_n)
            rgray <= 4'h0;
        else
            rgray <= rgray ^ r_increment;
    end

    always @(posedge wclk or negedge rst_n) begin
        if (!rst_n)
            { wr_rgray, rgray_cross } <= 8'h00;
        else
            { wr_rgray, rgray_cross } <= { rgray_cross, rgray };
    end

endmodule
