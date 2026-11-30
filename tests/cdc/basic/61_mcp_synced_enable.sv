// Test 61: bundled-data (MCP) transfer. The multi-bit data register is held
// in clk_a while a single-bit valid is synchronized into clk_b through a 2FF
// chain; the destination captures the bus only when the synchronized valid
// is high. The data crossing is qualified by a synchronized enable and must
// not be reported as an unsynchronized VIOLATION.
//
// Expected: 0 violations, 2 INFO (the valid 2FF synchronizer and the data
// transfer qualified by it, sync_type mux_sync), 2 crossings. The valid and
// data form one bundle, so no Ac_cdc03 reconvergence is reported.
module mcp_synced_enable (
    input  logic       clk_a,
    input  logic       clk_b,
    input  logic       rst_n,
    input  logic [7:0] din,
    input  logic       vld_a,
    output logic [7:0] dout
);
    logic [7:0] data_a;
    logic       vld_q, vld_s1, vld_s2;

    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin
            data_a <= '0;
            vld_q  <= 1'b0;
        end else begin
            vld_q <= vld_a;
            if (vld_a) data_a <= din;
        end

    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin
            vld_s1 <= 1'b0;
            vld_s2 <= 1'b0;
        end else begin
            vld_s1 <= vld_q;
            vld_s2 <= vld_s1;
        end

    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n)      dout <= '0;
        else if (vld_s2) dout <= data_a;
endmodule
