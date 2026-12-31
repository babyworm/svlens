module dut(input logic clk_a, clk_b, rst_n, update,
           output logic [1:0] status);
    logic [4:0] tx, meta, settled;
    logic [4:0] next_tx;
    always_comb begin
        case(tx)
            5'd0: next_tx = 5'd1;
            5'd1: next_tx = 5'd3;
            5'd3: next_tx = 5'd7;
            5'd7: next_tx = 5'd5;
            5'd5: next_tx = 5'd4;
            5'd4: next_tx = 5'd12;
            5'd12: next_tx = 5'd13;
            5'd13: next_tx = 5'd15;
            5'd15: next_tx = 5'd10;
            5'd10: next_tx = 5'd14;
            5'd14: next_tx = 5'd11;
            5'd11: next_tx = 5'd9;
            5'd9: next_tx = 5'd8;
            5'd8: next_tx = 5'd24;
            5'd24: next_tx = 5'd25;
            5'd25: next_tx = 5'd27;
            5'd27: next_tx = 5'd26;
            5'd26: next_tx = 5'd30;
            5'd30: next_tx = 5'd31;
            5'd31: next_tx = 5'd29;
            5'd29: next_tx = 5'd28;
            5'd28: next_tx = 5'd20;
            5'd20: next_tx = 5'd21;
            5'd21: next_tx = 5'd23;
            5'd23: next_tx = 5'd19;
            5'd19: next_tx = 5'd17;
            5'd17: next_tx = 5'd16;
            5'd16: next_tx = 5'd0;
            default: next_tx = '0;
        endcase
    end
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) tx <= '0;
        else if (update) tx <= next_tx;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin meta <= '0; settled <= '0; status <= '0; end
        else begin
            meta <= tx;
            settled <= meta;
            status <= {^settled, settled == 0};
        end
endmodule
