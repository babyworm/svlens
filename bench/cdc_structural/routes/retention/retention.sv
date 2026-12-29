// 47 independent capture enables share a sleep entry pulse.
// Each lane may choose any registered source or a constant zero.
module top #(
    parameter int P = 47,
    parameter int N = 96
) (
    input  logic src_clk, dst_clk, rst_ni, sleep_i,
    input  logic [N-1:0] data_i,
    input  logic [P-1:0] en_i, status_i,
    input  logic [2*P-1:0] mode_i,
    input  logic [7*P-1:0] sel_i,
    output logic [P-1:0] q
);
    wire [127:0] bus;
    wire [P-1:0] d, pad, trig;
    logic sleep_q;
    always_ff @(posedge dst_clk or negedge rst_ni)
        if (!rst_ni) sleep_q <= 1'b0;
        else sleep_q <= sleep_i;

    for (genvar i = 0; i < N; i++) begin : g_src
        logic src;
        always_ff @(posedge src_clk) src <= data_i[i];
        assign bus[i] = src;
    end
    assign bus[127:N] = '0;

    for (genvar k = 0; k < P; k++) begin : g_pad
        logic [1:0] mode;
        logic [6:0] sel;
        logic en, status;
        always_ff @(posedge dst_clk) begin
            mode <= mode_i[2*k+:2];
            sel <= sel_i[7*k+:7];
            en <= en_i[k];
            status <= status_i[k];
        end
        assign trig[k] = en & sleep_i & ~sleep_q;
        assign pad[k] = status ? q[k] : bus[sel];
        assign d[k] = mode == 0 ? 1'b0 : mode == 1 ? 1'b1 : mode == 2 ? 1'b0 : pad[k];
    end

    always_ff @(posedge dst_clk or negedge rst_ni) begin
        if (!rst_ni) q <= '0;
        else begin
            for (int k = 0; k < P; k++)
                if (trig[k]) q[k] <= d[k];
        end
    end
endmodule
