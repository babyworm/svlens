module registered_reqack_sva_tb;
    logic clk_src_i = 1'b0, clk_dst_i = 1'b0;
    logic rst_src_ni = 1'b0, rst_dst_ni = 1'b0;
    logic src_req_i = 1'b0, src_ack_o, dst_req_o, dst_ack_i;

    reqack_top reqack_top(.*);
    svlens_cdc_assertions checks();
    assign dst_ack_i = dst_req_o;

    always #5 clk_src_i = ~clk_src_i;
    always #7 clk_dst_i = ~clk_dst_i;

    initial begin
        repeat (2) @(negedge clk_src_i);
        rst_src_ni = 1'b1;
        rst_dst_ni = 1'b1;
        @(negedge clk_src_i);
        src_req_i = 1'b1;
`ifdef SVLENS_REQACK_HOLD_MUTATE
        @(negedge clk_src_i); // Withdraw before the synchronized ACK arrives.
`else
        wait (src_ack_o);
        @(posedge clk_src_i); // Sample the ACK before withdrawing the request.
        @(negedge clk_src_i);
`endif
        src_req_i = 1'b0;
        repeat (3) @(negedge clk_src_i);
        $finish;
    end

    initial begin
        #300 $fatal(1, "Request/ACK test timed out");
    end
endmodule
