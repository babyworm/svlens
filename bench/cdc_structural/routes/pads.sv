module top #(parameter int Pads = 47, Words = 96) (
    input logic clk_a, clk_b,
    input logic [Words-1:0] i,
    input logic [Pads-1:0][$clog2(Words+3)-1:0] sel,
    input logic [Pads-1:0] sleep,
    input logic [Pads-1:0] held_i,
    output wire [Pads-1:0] multi,
    output wire [Pads-1:0] local_only);
    localparam int S = $clog2(Words+3);
    wire [Words-1:0] mixed, same;
    for (genvar k=0; k<Words; ++k) begin : g
        logic q_a, q_b;
        always_ff @(posedge clk_a) q_a <= i[k];
        always_ff @(posedge clk_b) q_b <= i[k];
        assign mixed[k] = k < Words/2 ? q_a : q_b;
        assign same[k] = q_a;
    end
    wire [(1<<S)-1:0] table_a = {same, 3'b010};
    wire [(1<<S)-1:0] table_m = {mixed, 3'b010};
    logic [Pads-1:0] held;
    always_ff @(posedge clk_a) held <= held_i;
    for (genvar k=0; k<Pads; ++k) begin : mux
        assign multi[k] = sleep[k] ? held[k] : table_m[sel[k]];
        assign local_only[k] = sleep[k] ? held[k] : table_a[sel[k]];
    end
endmodule
