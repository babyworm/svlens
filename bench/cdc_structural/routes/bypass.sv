// The same register supplies the direct arm and the nested selector.
// The two instances differ only in their strap.
module bypass(input wire mode_i, sel_i, index_i, value_i,
              output wire mux_o, index_o);
    wire [1:0] candidates = {value_i, ~value_i};
    assign mux_o   = mode_i ? (sel_i ? value_i : ~value_i) : sel_i;
    assign index_o = mode_i ? candidates[index_i] : index_i;
endmodule

module top(input logic src_clk, dst_clk, sel_i, index_i, data_i,
           output logic safe_mux, safe_index, live_mux, live_index);
    logic sel_q, index_q, data_q;
    always_ff @(posedge src_clk) begin
        sel_q <= sel_i;
        index_q <= index_i;
        data_q <= data_i;
    end

    wire direct, direct_index, selected, indexed;
    bypass off_i(1'b0, sel_q, index_q, data_q, direct, direct_index);
    bypass on_i (1'b1, sel_q, index_q, data_q, selected, indexed);

    logic direct_q, direct_index_q, selected_q, indexed_q;
    always_ff @(posedge dst_clk) begin
        direct_q <= direct;
        direct_index_q <= direct_index;
        selected_q <= selected;
        indexed_q <= indexed;
        safe_mux <= direct_q;
        safe_index <= direct_index_q;
        live_mux <= selected_q;
        live_index <= indexed_q;
    end
endmodule
