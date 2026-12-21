// Test 103: Register-bank crossings. Three configuration registers in
// top.u_ip.u_reg (clk_a) are each sampled unsynchronized by eight
// clk_b flops: 24 VIOLATIONs from 3 sibling sources. This is the shape
// the waiver template folds into one subtree suggestion
// ("regbank_top.u_ip.u_reg.* -> *"); the golden pins the crossings.
//
// Expected: 24 violations, 0 cautions, 0 infos, 24 crossings.

module regbank_regs (
    input  logic clk_a,
    input  logic rst_n,
    input  logic [2:0] cfg_in,
    output logic cfg0_q,
    output logic cfg1_q,
    output logic cfg2_q
);
    always_ff @(posedge clk_a or negedge rst_n) begin
        if (!rst_n) begin
            cfg0_q <= 1'b0;
            cfg1_q <= 1'b0;
            cfg2_q <= 1'b0;
        end else begin
            cfg0_q <= cfg_in[0];
            cfg1_q <= cfg_in[1];
            cfg2_q <= cfg_in[2];
        end
    end
endmodule

module regbank_ip (
    input  logic clk_a,
    input  logic rst_n,
    input  logic [2:0] cfg_in,
    output logic cfg0_q,
    output logic cfg1_q,
    output logic cfg2_q
);
    regbank_regs u_reg (
        .clk_a(clk_a), .rst_n(rst_n), .cfg_in(cfg_in),
        .cfg0_q(cfg0_q), .cfg1_q(cfg1_q), .cfg2_q(cfg2_q)
    );
endmodule

module regbank_top (
    input  logic clk_a,
    input  logic clk_b,
    input  logic rst_n,
    input  logic [2:0] cfg_in,
    output logic [7:0] q
);
    logic cfg0_q, cfg1_q, cfg2_q;

    regbank_ip u_ip (
        .clk_a(clk_a), .rst_n(rst_n), .cfg_in(cfg_in),
        .cfg0_q(cfg0_q), .cfg1_q(cfg1_q), .cfg2_q(cfg2_q)
    );

    logic q0, q1, q2, q3, q4, q5, q6, q7;
    assign q = {q7, q6, q5, q4, q3, q2, q1, q0};

    always_ff @(posedge clk_b or negedge rst_n) begin
        if (!rst_n) begin
            q0 <= 1'b0; q1 <= 1'b0; q2 <= 1'b0; q3 <= 1'b0;
            q4 <= 1'b0; q5 <= 1'b0; q6 <= 1'b0; q7 <= 1'b0;
        end else begin
            q0 <= cfg0_q & cfg1_q & cfg2_q;
            q1 <= cfg0_q | cfg1_q | cfg2_q;
            q2 <= cfg0_q ^ cfg1_q ^ cfg2_q;
            q3 <= cfg0_q & (cfg1_q | cfg2_q);
            q4 <= cfg1_q & (cfg0_q | cfg2_q);
            q5 <= cfg2_q & (cfg0_q | cfg1_q);
            q6 <= (cfg0_q & cfg1_q) | cfg2_q;
            q7 <= (cfg1_q & cfg2_q) | cfg0_q;
        end
    end
endmodule
