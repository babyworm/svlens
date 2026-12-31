// Local cut at the final Flash RMA entry. Reset initializes the cut, not chip boot.
module ack_probe #(
    parameter bit COMPLETE = 1, HEALTHY = 1,
    parameter logic [3:0] INIT = 4'b0101
) (
    input logic main_clk, io_clk, rst_n,
    output logic [1:0][3:0] copies
);
    localparam logic [3:0] Off = 4'b0101, On = 4'b1010;
    localparam logic [3:0] Wipe = 6, Response = 7, Invalid = 8;
    logic [3:0] state_q, rma_ack_q, first_q, second_q;
    always_ff @(posedge main_clk or negedge rst_n) begin
        if (!rst_n) begin
            state_q <= Wipe;
            rma_ack_q <= Off;
        end else begin
            if (state_q == Wipe && COMPLETE)
                state_q <= HEALTHY ? Response : Invalid;
            rma_ack_q <= state_q == Response && HEALTHY ? On : Off;
        end
    end

    always_ff @(posedge io_clk or negedge rst_n) begin
        if (!rst_n) begin
            first_q <= INIT;
            second_q <= INIT;
        end else begin
            first_q <= rma_ack_q;
            second_q <= first_q;
        end
    end
    assign copies = {second_q, second_q};
endmodule
