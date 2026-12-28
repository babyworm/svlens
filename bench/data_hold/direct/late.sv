module late #(parameter int Wait = 90) (input logic clk_a, clk_b, rst_n, output logic [1:0] stage2);
    logic [6:0] age;
    logic [1:0] word_q, stage1;
    always_ff @(posedge clk_a or negedge rst_n) begin
        if (!rst_n) begin
            age <= '0;
            word_q <= '0;
        end else if (age < 7'(Wait))
            age <= age + 1'b1;
        else
            word_q <= 2'b11;
    end
    always_ff @(posedge clk_b or negedge rst_n) begin
        if (!rst_n) begin
            stage1 <= '0;
            stage2 <= '0;
        end else begin
            stage1 <= word_q;
            stage2 <= stage1;
        end
    end
endmodule
