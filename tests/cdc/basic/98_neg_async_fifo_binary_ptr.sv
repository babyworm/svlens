// Test 98 (negative pair of 97): same FIFO shape, but the pointers
// that cross are the binary pointers, not gray-coded ones. Per-bit
// 2-FF synchronization of a binary pointer does not make the storage
// data path safe, so the structure must NOT be recognized as an async
// FIFO: no fifo_structure annotation, and the storage-sourced
// crossings stay VIOLATIONs.
//
// Expected: 3 violations, 2 cautions, 0 infos, 5 crossings.

module async_fifo_binary_mini (
    input  logic       clk_wr_i,
    input  logic       clk_rd_i,
    input  logic       rst_ni,
    input  logic       wvalid_i,
    input  logic [7:0] wdata_i,
    input  logic       rready_i,
    output logic [7:0] rdata_o,
    output logic       rvalid_o
);
    logic [2:0] fifo_wptr_q, fifo_rptr_q;
    logic [2:0] fifo_wptr_sync1, fifo_wptr_sync2;
    logic [2:0] fifo_rptr_sync1, fifo_rptr_sync2;
    logic [7:0] storage [4];

    always_ff @(posedge clk_wr_i or negedge rst_ni) begin
        if (!rst_ni) fifo_wptr_q <= 3'h0;
        else if (wvalid_i) fifo_wptr_q <= fifo_wptr_q + 3'h1;
    end

    always_ff @(posedge clk_rd_i or negedge rst_ni) begin
        if (!rst_ni) fifo_rptr_q <= 3'h0;
        else if (rready_i && rvalid_o) fifo_rptr_q <= fifo_rptr_q + 3'h1;
    end

    // Binary pointer synchronizers, both directions: not gray code.
    always_ff @(posedge clk_rd_i or negedge rst_ni) begin
        if (!rst_ni) begin
            fifo_wptr_sync1 <= 3'h0;
            fifo_wptr_sync2 <= 3'h0;
        end else begin
            fifo_wptr_sync1 <= fifo_wptr_q;
            fifo_wptr_sync2 <= fifo_wptr_sync1;
        end
    end

    always_ff @(posedge clk_wr_i or negedge rst_ni) begin
        if (!rst_ni) begin
            fifo_rptr_sync1 <= 3'h0;
            fifo_rptr_sync2 <= 3'h0;
        end else begin
            fifo_rptr_sync1 <= fifo_rptr_q;
            fifo_rptr_sync2 <= fifo_rptr_sync1;
        end
    end

    always_ff @(posedge clk_wr_i) begin
        if (wvalid_i)
            storage[fifo_wptr_q[1:0]] <= wdata_i;
    end

    assign rdata_o  = storage[fifo_rptr_q[1:0]];
    assign rvalid_o = (fifo_wptr_sync2 != fifo_rptr_q);
endmodule

module neg_async_fifo_binary_ptr (
    input  logic       clk_wr_i,
    input  logic       clk_rd_i,
    input  logic       rst_ni,
    input  logic       wvalid_i,
    input  logic [7:0] wdata_i,
    input  logic       rready_i,
    input  logic       irq_i,
    output logic [7:0] q_o,
    output logic [7:0] q2_o,
    output logic       irq_q_o
);
    logic [7:0] rdata;
    logic       rvalid;
    logic [7:0] mask_q;
    logic       irq_wr_q;

    async_fifo_binary_mini u_fifo (
        .clk_wr_i (clk_wr_i),
        .clk_rd_i (clk_rd_i),
        .rst_ni   (rst_ni),
        .wvalid_i (wvalid_i),
        .wdata_i  (wdata_i),
        .rready_i (rready_i),
        .rdata_o  (rdata),
        .rvalid_o (rvalid)
    );

    always_ff @(posedge clk_rd_i or negedge rst_ni) begin
        if (!rst_ni) begin
            q_o    <= 8'h0;
            q2_o   <= 8'h0;
            mask_q <= 8'h0;
        end else begin
            mask_q <= mask_q + 8'h1;
            if (rvalid)
                q_o <= rdata;
            q2_o <= rdata ^ mask_q;
        end
    end

    always_ff @(posedge clk_wr_i or negedge rst_ni) begin
        if (!rst_ni) irq_wr_q <= 1'b0;
        else         irq_wr_q <= irq_i;
    end
    always_ff @(posedge clk_rd_i or negedge rst_ni) begin
        if (!rst_ni) irq_q_o <= 1'b0;
        else         irq_q_o <= irq_wr_q;
    end
endmodule
