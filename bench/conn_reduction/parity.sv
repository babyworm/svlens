// A byte and a packed register field feed one parity input.
// The two input bits deliberately occupy different register fields.
typedef struct packed {
    logic odd;
    logic reserved;
} mode_t;

module byte_source(input wire [7:0] d, output wire [7:0] q);
    assign q = d;
endmodule

module mode_source(input wire [1:0] d, output wire mode_t q);
    assign q = d;
endmodule

module pin(input wire i, output wire q);
    assign q = i;
endmodule

module parity_pins(input wire [7:0] d, input wire [1:0] m,
                   output wire inline_p, named_p, low, masked, even, any_bit, all_bits,
                   no_bits, some_zero, cancelled, blocked, mode_only);
    wire [7:0] data;
    wire mode_t mode;
    byte_source tx(d, data);
    mode_source cfg(m, mode);
    wire parity = (^data) ^ mode.odd;

    pin u_inline_p((^data) ^ mode.odd, inline_p);
    pin u_named_p(parity, named_p);
    pin u_low(mode.odd ^ (^data[3:0]), low);
    pin u_masked(^(data & 8'ha5), masked);
    pin u_even(~^data, even);
    pin u_any_bit(|data[7:4], any_bit);
    pin u_all_bits(&data, all_bits);
    pin u_no_bits(~|data, no_bits);
    pin u_some_zero(~&data[3:0], some_zero);
    pin u_cancelled((^data) ^ (^data), cancelled);
    pin u_blocked((^data) & 1'b0, blocked);
    pin u_mode_only((^data) ^ (^data) ^ mode.odd, mode_only);
endmodule
