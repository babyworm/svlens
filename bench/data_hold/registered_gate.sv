// Reduced from the RC1 enable cases. One gate waits for an enable FF.
// The other passes every second rising edge after reset.
module registered_gate (
    input logic clk_a, clk_b, rst_n, en_a, send, d,
    output logic data_b
);
    logic ce_a, ce_b, latched_a, latched_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) ce_a <= 0;
        else ce_a <= en_a;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) ce_b <= 0;
        else ce_b <= ~ce_b;
    always_latch if (!clk_a) latched_a = ce_a;
    always_latch if (!clk_b) latched_b = ce_b;
    wire gclk_a = clk_a & latched_a;
    wire gclk_b = clk_b & latched_b;

    logic req, data_a, ack;
    logic [1:0] seen;
    always_ff @(posedge gclk_a or negedge rst_n)
        if (!rst_n) {req, data_a} <= '0;
        else if (send) begin
            req <= 1;
            data_a <= d;
        end
    always_ff @(posedge gclk_b or negedge rst_n)
        if (!rst_n) {seen, ack, data_b} <= '0;
        else begin
            seen <= {seen[0], req};
            ack <= seen[1];
            if (seen[1] && !ack) data_b <= data_a;
        end
endmodule
