// Across 256 possible writes each enable FF controls all 512 result bits.
module top(
    input logic clk, input logic [6:0] addr_i,
    input logic [17:0] valid_i, input logic [1:0] data_i,
    output logic [1:0][127:0][1:0] q
);
    logic [6:0] addr;
    logic [1:0] data;
    logic [17:0] valid;
    for (genvar i = 0; i < 18; i++) begin : g
        always_ff @(posedge clk) valid[i] <= valid_i[i];
    end
    always_ff @(posedge clk) begin
        addr <= addr_i;
        data <= data_i;
    end

    logic [1:0][127:0][1:0] next_d;
    always_comb begin
        next_d = q;
        if (&valid) begin
            for (int j = 0; j < 2; j++) next_d[j][addr] = {2{data[j]}};
        end
    end
    always_ff @(posedge clk) q <= next_d;
endmodule
