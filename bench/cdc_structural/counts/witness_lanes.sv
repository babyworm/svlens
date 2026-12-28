// On the first receiver edge only lane 1 has a conditional payload read.
module witness_lanes #(parameter integer MODE = 0) (
    input logic clk_a, clk_b, send, aux, d, output logic [2:0] data_b = 0
);
    logic data_a = 0, later = 0;
    always_ff @(posedge clk_a) if (send) data_a <= d;
    always_ff @(posedge clk_b) begin
        later <= 1'b1;
        data_b[0] <= data_a;
        if (aux) begin
            if (MODE == 0) data_b[1] <= !data_a;
            if (MODE == 1) data_b[1] <= data_a;
            if (MODE == 2 && data_a) data_b[1] <= 1'b1;
        end
        if (later) data_b[2] <= data_a;
    end
endmodule
