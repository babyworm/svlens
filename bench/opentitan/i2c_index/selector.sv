module top(
    input logic clk_i, pad_clk_i, clear_i,
    input logic [3:0] target_i,
    input logic [2:0] host_i,
    input logic [5:0] state_i,
    input logic [7:0] tx_fifo_rdata_i, fmt_byte_i,
    input logic sda_i,
    output logic intr_q, mio_oe_retreg_q, acq_q
);
    logic [3:0] bit_idx;
    logic [2:0] bit_index;
    logic [5:0] state_q;
    logic sda_temp, event_sda_interference_o, acq_fifo_wvalid_o;

    always_ff @(posedge clk_i) begin
        bit_idx <= target_i;
        bit_index <= host_i;
        state_q <= state_i;
    end

    // Host sends in 7..9, target sends in 32..34. Acquisition uses all four bits.
    always_comb begin
        sda_temp = 1'b1;
        event_sda_interference_o = 1'b0;
        acq_fifo_wvalid_o = 1'b0;
        unique case (state_q)
            6'd7, 6'd8, 6'd9: begin
                sda_temp = fmt_byte_i[bit_index];
                if (sda_temp && !sda_i) event_sda_interference_o = 1'b1;
            end
            6'd32, 6'd33, 6'd34: begin
                sda_temp = tx_fifo_rdata_i[3'(bit_idx)];
            end
            6'd36: acq_fifo_wvalid_o = (bit_idx == 4'd9);
            default: ;
        endcase
    end

    // Clear the previous interrupt before a sample. The selected MIO captures inverted SDA.
    always_ff @(posedge clk_i) begin
        intr_q <= clear_i ? 1'b0 : intr_q | event_sda_interference_o;
        acq_q <= acq_fifo_wvalid_o;
    end
    always_ff @(posedge pad_clk_i) mio_oe_retreg_q <= ~sda_temp;
endmodule
