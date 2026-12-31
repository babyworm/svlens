module dut(input logic clk_a, clk_b, rst_n, update,
           output logic [1:0] status);
    logic [4:0] tx, meta, settled;
    logic [4:0] pos;
    wire back = pos >= 5'd10;
    wire [4:0] folded = back ? 5'd19 - pos : pos;
    wire [3:0] gray = folded[3:0] ^ (folded[3:0] >> 1);
    always_ff @(posedge clk_a or negedge rst_n) begin
        if (!rst_n) begin
            pos <= '0;
            tx <= '0;
        end else begin
            if (update) begin
                if (pos == 5'd19) pos <= '0;
                else pos <= pos + 1'b1;
            end
            tx <= {back, {gray[3:1], gray[0] ^ back}};
        end
    end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin meta <= '0; settled <= '0; status <= '0; end
        else begin
            meta <= tx;
            settled <= meta;
            status <= {^settled, settled == 0};
        end
endmodule
