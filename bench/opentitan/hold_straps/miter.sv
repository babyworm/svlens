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

// Re-evaluate both TAP reset routes after an actual selector update.
module postreset_check (
    input wire [4:0] state,
    input wire sampled, hold, pad, root_rst, scan_rst,
    input wire [3:0] dft, debug, scan,
    input wire [1:0] q,
    output wire rst_n, alias_error, strap, continuous,
    output wire [1:0] updated,
    output wire [25:0] loads, next_loads
);
    wire pin_n, sys_n;
    resets select_reset (.*);
    assign alias_error = |({rst_n, pin_n, sys_n} ^ {3{root_rst}});
    strap_check selector (.changed(), .*);
    route current (.pin_scan(scan), .*);
    route next_state (.pin_scan(scan), .q(updated), .loads(next_loads), .*);
endmodule
