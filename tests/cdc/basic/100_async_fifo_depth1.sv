// Test 100: depth-1 async FIFO (prim_fifo_async at Depth == 1): a
// one-entry storage memory written through a constant index and
// 1-bit toggle pointers (gray_d = ptr_d) synchronized in both
// directions, with read data fanning out combinationally to two
// read-domain flops. The storage-sourced crossings are recognized
// as the FIFO data path (fifo_structure role "storage", gray
// evidence "proven" -- a toggle changes at most its one bit) and
// reported as INFO async_fifo instead of independent VIOLATIONs.
// An unrelated unsynchronized level crossing in the same design
// stays a VIOLATION.
//
// Expected: 1 violation, 0 cautions, 4 infos, 5 crossings.

module async_fifo_depth1_mini (
    input  logic       clk_wr_i,
    input  logic       clk_rd_i,
    input  logic       rst_ni,
    input  logic       wvalid_i,
    input  logic [7:0] wdata_i,
    input  logic       rready_i,
    output logic [7:0] rdata_o,
    output logic       rvalid_o
);
    logic fifo_wptr_q, fifo_rptr_q;
    logic fifo_wptr_gray_q, fifo_rptr_gray_q;
    logic fifo_wptr_d, fifo_rptr_d;
    logic fifo_wptr_gray_d, fifo_rptr_gray_d;
    logic fifo_wptr_gray_sync1, fifo_wptr_gray_sync2;
    logic fifo_rptr_gray_sync1, fifo_rptr_gray_sync2;
    logic [7:0] storage [1];

    assign fifo_wptr_d      = fifo_wptr_q + 1'b1;
    assign fifo_rptr_d      = fifo_rptr_q + 1'b1;
    assign fifo_wptr_gray_d = fifo_wptr_d;
    assign fifo_rptr_gray_d = fifo_rptr_d;

    // Counter and toggle pointer in separate blocks under the same
    // enable, as in prim_fifo_async.
    always_ff @(posedge clk_wr_i or negedge rst_ni) begin
        if (!rst_ni)       fifo_wptr_q <= 1'b0;
        else if (wvalid_i) fifo_wptr_q <= fifo_wptr_d;
    end
    always_ff @(posedge clk_wr_i or negedge rst_ni) begin
        if (!rst_ni)       fifo_wptr_gray_q <= 1'b0;
        else if (wvalid_i) fifo_wptr_gray_q <= fifo_wptr_gray_d;
    end
    always_ff @(posedge clk_rd_i or negedge rst_ni) begin
        if (!rst_ni)               fifo_rptr_q <= 1'b0;
        else if (rready_i && rvalid_o) fifo_rptr_q <= fifo_rptr_d;
    end
    always_ff @(posedge clk_rd_i or negedge rst_ni) begin
        if (!rst_ni)               fifo_rptr_gray_q <= 1'b0;
        else if (rready_i && rvalid_o) fifo_rptr_gray_q <= fifo_rptr_gray_d;
    end

    // Toggle pointer synchronizers, both directions.
    always_ff @(posedge clk_rd_i or negedge rst_ni) begin
        if (!rst_ni) begin
            fifo_wptr_gray_sync1 <= 1'b0;
            fifo_wptr_gray_sync2 <= 1'b0;
        end else begin
            fifo_wptr_gray_sync1 <= fifo_wptr_gray_q;
            fifo_wptr_gray_sync2 <= fifo_wptr_gray_sync1;
        end
    end
    always_ff @(posedge clk_wr_i or negedge rst_ni) begin
        if (!rst_ni) begin
            fifo_rptr_gray_sync1 <= 1'b0;
            fifo_rptr_gray_sync2 <= 1'b0;
        end else begin
            fifo_rptr_gray_sync1 <= fifo_rptr_gray_q;
            fifo_rptr_gray_sync2 <= fifo_rptr_gray_sync1;
        end
    end

    always_ff @(posedge clk_wr_i) begin
        if (wvalid_i)
            storage[0] <= wdata_i;
    end

    assign rdata_o  = storage[0];
    assign rvalid_o = (fifo_wptr_gray_sync2 != fifo_rptr_gray_q);
endmodule

module async_fifo_depth1 (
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

    async_fifo_depth1_mini u_fifo (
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

    // Unrelated unsynchronized level crossing: must stay a VIOLATION
    // even though a recognized FIFO sits in the design.
    always_ff @(posedge clk_wr_i or negedge rst_ni) begin
        if (!rst_ni) irq_wr_q <= 1'b0;
        else         irq_wr_q <= irq_i;
    end
    always_ff @(posedge clk_rd_i or negedge rst_ni) begin
        if (!rst_ni) irq_q_o <= 1'b0;
        else         irq_q_o <= irq_wr_q;
    end
endmodule
