// Test 79: combinational fanout of the raw source at an output port.
// qa (clk_a) is properly 2-FF synchronized into clk_b, but the output
// also combines the unsynchronized qa with the synchronized s2:
// `q = s2 & qa`. There is no FF-to-FF crossing on the raw path, so
// default mode used to report only the clean INFO crossing; the
// Port_output boundary finding was --extended-checks only. It is now
// part of the default checks.
//
// Expected: 0 violations, 1 caution (Port_output), 1 INFO (two_ff),
// 2 crossings, exit 0.

module comb_output_fanout (
    input  logic clk_a, input logic clk_b, input logic rst_n,
    input  logic d, output logic q
);
    logic qa, s1, s2;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) qa <= 1'b0; else qa <= d;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin s1 <= 1'b0; s2 <= 1'b0; end
        else begin s1 <= qa; s2 <= s1; end
    assign q = s2 & qa;
endmodule
