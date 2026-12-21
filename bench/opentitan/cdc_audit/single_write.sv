module single_write #(parameter int unsigned Depth = 2, parameter int unsigned ExpectedReads = 1);
    logic wc = 0, rc = 0, rst_n = 0, send = 0;
    wire ready, valid;
    wire [15:0] data;
    int unsigned writes = 0, reads = 0;
    always #5 wc = !wc;
    always #13 rc = !rc;
    prim_fifo_async #(.Width(16), .Depth(Depth)) dut (
        .clk_wr_i(wc), .rst_wr_ni(rst_n), .wvalid_i(send), .wready_o(ready),
        .wdata_i(16'h39ac), .wdepth_o(),
        .clk_rd_i(rc), .rst_rd_ni(rst_n), .rready_i(1'b1), .rvalid_o(valid),
        .rdata_o(data), .rdepth_o()
    );
    always @(posedge wc)
        if (rst_n && send && ready) writes++;
    always @(posedge rc)
        if (rst_n && valid) begin
            reads++;
            if (data !== 16'h39ac) $fatal(1, "Unexpected data %h", data);
        end
    initial begin
        repeat (3) @(negedge rc);
        rst_n = 1;
        @(negedge wc); send = 1;
        @(negedge wc); send = 0;
        repeat (12) @(negedge rc);
        $display("depth=%0d writes=%0d reads=%0d valid=%b", Depth, writes, reads, valid);
        if (writes != 1 || reads != ExpectedReads || valid) $fatal(1, "Unexpected transfer count");
        $finish;
    end
endmodule
