module dut(
    input logic clk_a, clk_b, rst_n, update,
    output logic [1:0] status);
    logic [3:0] slot, tx, meta, settled;
    wire [3:0] shifted = slot + 4'd1;
    always_ff @(posedge clk_a or negedge rst_n) begin
        if (!rst_n) begin
            slot <= 0;
            tx <= 0;
        end else begin
            if (update) slot <= (slot == 4'd13) ? 0 : slot + 1'b1;
            tx <= (shifted ^ (shifted >> 1)) ^ 4'd1;
        end
    end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin meta <= 0; settled <= 0; status <= 0; end
        else begin
            meta <= tx;
            settled <= meta;
            status <= {^settled, settled == 0};
        end
endmodule
