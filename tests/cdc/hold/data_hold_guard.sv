// A decoded grant is incompatible with the idle arm of this sender.
// The bypass variant allows that wide arm to affect a real capture.
module data_hold_guard #(parameter bit Bypass = 0, Mask = 0) (
    input logic a, b, rst_n, mode, load, d, bypass,
    input logic [255:0] side,
    output logic data_b
);
    logic data_a;
    wire grant = (mode & d) | (mode & load);
    wire select_side = (grant & ~mode) | (Bypass & bypass);
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) data_a <= 0;
        else if (Mask) data_a <= (select_side & (^side)) | d;
        else data_a <= select_side ? ^side : d;

    always_ff @(posedge b or negedge rst_n)
        if (!rst_n) data_b <= 0;
        else if (load) data_b <= data_a;
endmodule
