// The same gateway cut is used for both an arbitrary D-pin step and a
// reachable two-interrupt transaction at its external interface.
module observe (
    input clk_i, rst_ni,
    input [179:0] src_i, le_i, claim_i, complete_i,
    output wire exact
);
    wire [179:0] ia, ip_o, src_q;
    gateway dut (.*);
    wire [179:0] request = src_i & ~(le_i & src_q);
    reg [179:0] active, pending;
    always @(posedge clk_i) begin
        active  <= (ia & (ip_o | ~complete_i)) | (~ia & request);
        pending <= (ip_o & ~claim_i) | (~ip_o & ~ia & request);
    end
    assign exact = active == ia && pending == ip_o;
endmodule

module schedule (
    input clk_tx, clk_i, rst_ni, start, drop, claim, complete,
    input late, edge_mode,
    input [7:0] id,
    output wire ok
);
    reg [179:0] selected, payload;
    reg edge_select, change_late;
    wire [179:0] mask = 180'b1 << ((id > 0 && id < 180) ? id : 1);
    wire [179:0] ia, ip_o, src_q;
    gateway dut (.clk_i, .rst_ni, .ia, .ip_o, .src_q, .src_i(payload),
                 .le_i({180{edge_select}}), .claim_i(claim ? selected : 0),
                 .complete_i(complete ? selected : 0));
    reg accepted, claimed, released;
    always @(posedge clk_tx) begin
        if (start) begin
            selected <= mask;
            payload <= mask;
            edge_select <= edge_mode;
            change_late <= late;
        end else if (drop) begin
            payload <= 0;
            accepted <= ia == selected && ip_o == selected;
        end else if (claim) begin
            payload <= change_late ? 0 : selected;
            claimed <= ia == selected && ip_o == 0;
        end else begin
            payload <= selected;
            released <= ia == 0 && ip_o == 0 && src_q == payload &&
                        payload == (change_late ? 0 : selected);
        end
    end
    wire [179:0] expected = change_late || !edge_select ? selected : 0;
    assign ok = accepted && claimed && released && selected != 0 &&
                src_q == selected && ia == expected && ip_o == expected;
endmodule
