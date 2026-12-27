// With both enables tied high the two low-transparent latches pass every
// rising edge. The staged sweep then supplies independent reference labels.
module gated (
    input  logic clk_a, clk_b, en_a, en_b, rst_n, send, ready, d,
    output logic accept, take, data_a, data_b, ack
);
    logic latched_a, latched_b;
    always_latch if (!clk_a) latched_a = en_a;
    always_latch if (!clk_b) latched_b = en_b;
    wire gclk_a = clk_a & latched_a;
    wire gclk_b = clk_b & latched_b;

    staged #(.Early(1'b1)) u (.clk_a(gclk_a), .clk_b(gclk_b), .*);
endmodule
