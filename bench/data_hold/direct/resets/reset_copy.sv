module reset_copy #(parameter int Reset = 5, Mode = 0) (
    input logic clk_a, clk_b, rst, allow,
    input logic [3:0] d,
    output logic [3:0] stage2
);
    logic [3:0] word_q, stage1;
    always_ff @(posedge clk_a) word_q <= d;

`ifdef HIGH
    always_ff @(posedge clk_b or posedge rst) begin
        if (rst) begin
`else
    always_ff @(posedge clk_b or negedge rst) begin
        if (!rst) begin
`endif
            stage1 <= Reset[3:0];
            stage2 <= Reset[3:0];
        end else begin
            if (Mode == 0) stage1 <= word_q;
            else if (Mode == 1) stage1 <= ~word_q;
            else if (Mode == 2) stage1 <= word_q | {4{allow}};
            else if (Mode == 3) begin
                if (allow) stage1 <= word_q;
            end else if (Mode == 4) stage1 <= word_q ^ 4'b0001;
            else if (Mode == 5) stage1 <= {word_q[0], word_q[1], word_q[2], word_q[3]};
            stage2 <= stage1;
        end
    end
endmodule
