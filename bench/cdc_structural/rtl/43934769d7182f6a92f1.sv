module dut(
    input logic clk_a, clk_b, rst_n, update, event_in, clear,
    input logic [2:0] mode,
    output logic valid, output logic [2:0] action);
    logic tx, meta, settled;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) tx <= 0; else if (update) tx <= event_in;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) meta <= 0; else meta <= tx;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) settled <= 0; else settled <= meta;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) action <= 0; else if (clear) action <= 0; else if (settled) action[0] <= 1;
    assign valid = settled;
endmodule
