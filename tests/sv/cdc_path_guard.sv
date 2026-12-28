// The condition, not the data assignment, reads the asynchronous control.
module cdc_path_guard(input logic src_clk, dst_clk, enable_i, data_i,
                      output logic capture_q);
    logic enable_q;
    always_ff @(posedge src_clk) enable_q <= enable_i;
    wire blocked = ~enable_q;
    always_ff @(posedge dst_clk)
        if (blocked)
            capture_q <= data_i;
endmodule
