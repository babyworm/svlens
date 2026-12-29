// Original one-transfer timing model. See README.md for the OpenTitan cut.
module probe #(parameter integer WRITE_EDGE = 6) (
    input logic otp_clk, main_clk, rst_n,
    output logic grant, take, sample
);
    logic [3:0] age;
    logic payload, ack_q, first_q, second_q, seen_q;
    assign grant = age == 0;

    // OTP edge 0 sends the ACK. A single later write changes a synthetic bit.
    always_ff @(posedge otp_clk or negedge rst_n) begin
        if (!rst_n) begin
            age <= '0;
            payload <= 1'b0;
            ack_q <= 1'b0;
        end else begin
            if (grant) ack_q <= 1'b1;
            if (age <= WRITE_EDGE) age <= age + 1'b1;
            if (age == WRITE_EDGE) payload <= 1'b1;
        end
    end

    // First pending request, matching parity, no escalation or register on the bus.
    assign take = second_q ^ seen_q;
    always_ff @(posedge main_clk or negedge rst_n) begin
        if (!rst_n) begin
            first_q <= 1'b0;
            second_q <= 1'b0;
            seen_q <= 1'b0;
            sample <= 1'b0;
        end else begin
            first_q <= ack_q;
            second_q <= first_q;
            if (take) begin
                seen_q <= !seen_q;
                sample <= payload;
            end
        end
    end
endmodule
