// One traceable source and a separate combinational feedback loop share the D input.
module cdc_path_partial(input logic src_clk, dst_clk, data_i, mask_i,
                        output logic capture_q);
    logic payload_q;
    always_ff @(posedge src_clk) payload_q <= data_i;
    wire feedback;
    assign feedback = feedback ^ mask_i;
    wire forwarded = payload_q | feedback;
    always_ff @(posedge dst_clk) capture_q <= forwarded;
endmodule
