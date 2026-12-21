// Equal periods do not imply matching falling edges after a duty-cycle change.
module generated_duty_cycle (
    input logic clk_a, clk_b, d,
    output logic q
);
    logic stage;
    always_ff @(negedge clk_a) stage <= d;
    always_ff @(negedge clk_b) q <= stage;
endmodule
