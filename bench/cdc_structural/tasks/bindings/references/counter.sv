module top(input logic clk, en, output logic [2:0] by_ref);
    task automatic up(ref logic [2:0] x);
        x = x + 3'd1;
    endtask
    always @(posedge clk or negedge en)
        if (!en) by_ref = '0;
        else up(by_ref);
endmodule
