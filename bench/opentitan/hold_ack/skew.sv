// A single mixed sample at the synchronizer input, followed by stable On.
module skew;
    logic clk_i = 0, rst_ni = 1;
    logic [3:0] lc_en_i, mixed;
    wire [1:0][3:0] lc_en_o;
    prim_lc_sync #(.NumCopies(2)) receiver (.*);

    task automatic check(input logic [3:0] expected);
        #1 clk_i = 1;
        #1 clk_i = 0;
        if (lc_en_o !== {expected, expected}) $fatal(1, "wrong code or copy disagreement");
    endtask

    integer invalid;
    initial begin
        invalid = 0;
        for (integer lanes = 0; lanes < 16; lanes = lanes + 1) begin
            #1 rst_ni = 0;
            #1 rst_ni = 1;
            mixed = (4'b1010 & lanes[3:0]) | (4'b0101 & ~lanes[3:0]);
            lc_en_i = mixed;
            check(4'b0101);
            lc_en_i = 4'b1010;
            check(mixed);
            if (lc_en_o[0] != 4'b1010 && lc_en_o[0] != 4'b0101) invalid = invalid + 1;
            check(4'b1010);
        end
        if (invalid != 14) $fatal(1, "wrong transient count");
        $display("Verified 16 skew masks with %0d intermediate codes.", invalid);
    end
endmodule
