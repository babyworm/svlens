module dut(input logic clk_a, clk_b, rst_n, update,
           output logic [1:0] status);
    logic [12:0] tx, meta, settled;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) tx <= '0;
        else if (update) tx <= {tx[11:0], ~tx[12:12]};
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin meta <= '0; settled <= '0; status <= '0; end
        else begin
            meta <= tx;
            settled <= meta;
            status <= {^settled, settled == 0};
        end
endmodule
