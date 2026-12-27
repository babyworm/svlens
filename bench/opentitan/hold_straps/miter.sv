// One update of the actual tap selector with its active-low async load.
module strap_check (
    input wire [4:0] state,
    input wire sampled, hold, pad, rst_n,
    input wire [3:0] dft, debug,
    input wire [1:0] q,
    output wire strap, continuous,
    output wire [1:0] updated, changed
);
    wire [1:0] d, ad;
    sampling dut (.*);
    assign updated = rst_n ? d : ad;
    assign changed = q ^ updated;
endmodule

// Only the reset-manager source changes between copies. The normal model
// shares scanmode across all muxes. The mutant can skew the pinmux select.
module reset_check (
    input wire [3:0] scan, debug,
    input wire scan_rst, pad, split,
    input wire [1:0] q,
    output wire [3:0] pin_scan,
    output wire [25:0] delta
);
    wire [25:0] low, high;
    assign pin_scan = split ? 4'b1010 : scan;
    route a (.root_rst(1'b0), .loads(low), .*);
    route b (.root_rst(1'b1), .loads(high), .*);
    assign delta = low ^ high;
endmodule
