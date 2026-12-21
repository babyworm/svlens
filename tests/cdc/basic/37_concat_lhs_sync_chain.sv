// Test 37: LHS-concatenation 2-FF sync chain. Mirrors the ZipCPU
// afifo.v idiom that compresses a 2-FF sync stage into one always
// statement using LHS / RHS concatenations:
//
//   { wr_rgray, rgray_cross } <= { rgray_cross, rgray };
//
// Semantically: rgray_cross gets rgray (first stage), wr_rgray gets
// the previous rgray_cross (second stage) -- a textbook 2-FF chain.
//
// The source is a real gray counter: a binary counter registered in
// rclk, with rgray registering (rbin_next >> 1) ^ rbin_next, so the
// gray encoding is proven by structure, not by the signal name.
// The unproven form (rgray <= rgray ^ r_increment) is fixture 76.
//
// Expected: 0 violations, 0 cautions, 1 INFO crossing
// (rgray -> rgray_cross via 2-FF concat sync), 1 crossing.
//
// Pre-fix svlens behaviour (codified gap): 0 crossings -- the
// connectivity tracker walks AssignmentExpression LHS as
// NamedValueExpression only, so a Concatenation LHS is silently
// dropped from FFEdge construction.

module concat_lhs_sync_chain (
    input  wire       wclk,
    input  wire       rclk,
    input  wire       rst_n,
    input  wire       r_en
);

    reg [3:0] rbin, rgray;
    reg [3:0] rgray_cross, wr_rgray;
    wire [3:0] rbin_next = rbin + {3'b000, r_en};

    always @(posedge rclk or negedge rst_n) begin
        if (!rst_n) begin
            rbin  <= 4'h0;
            rgray <= 4'h0;
        end else begin
            rbin  <= rbin_next;
            rgray <= (rbin_next >> 1) ^ rbin_next;
        end
    end

    always @(posedge wclk or negedge rst_n) begin
        if (!rst_n)
            { wr_rgray, rgray_cross } <= 8'h00;
        else
            { wr_rgray, rgray_cross } <= { rgray_cross, rgray };
    end

endmodule
