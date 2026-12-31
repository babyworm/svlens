// Repair drives exactly the otherwise floating lanes. Every receiver samples 8 bits.
module source(input wire [3:0] d, output wire [3:0] q);
    assign q = d;
endmodule

module receiver(input wire [7:0] i, output wire [7:0] q);
    assign q = i;
endmodule

module masked_inputs #(parameter bit Repair = 0) (
    input wire [3:0] d, side,
    output wire [7:0] inverted, parity, pass_some, force_some, parameterized,
    shifted_right, shifted_left, field, ascending, relayed, moved, flags,
    pass_low, force_high, all_zero, no_gap, no_source, padding, signed_wide, literal_x
);
    localparam logic [7:0] Mask = 8'ha5;
    wire [7:0] bus;
    wire [0:7] reverse_bus;
    wire signed [3:0] narrow = side;
    wire [7:0] full = {side,side};
    source tx(d, bus[3:0]);
    assign reverse_bus[4:7] = side;
    if (Repair) begin : gen_fill
        assign bus[7:4] = side;
        assign reverse_bus[0:3] = side;
    end

    receiver u_inverted(bus ^ 8'hff, inverted);
    receiver u_parity(8'h0f ~^ bus, parity);
    receiver u_pass_some(bus & 8'h70, pass_some);
    receiver u_force_some(8'hd2 | bus, force_some);
    receiver u_parameterized(bus & Mask, parameterized);
    receiver u_shifted_right(bus >> 4, shifted_right);
    receiver u_shifted_left(bus << 1, shifted_left);
    receiver u_field({4'b0, bus[7:4] & 4'h3}, field);
    receiver u_ascending(reverse_bus & 8'h90, ascending);

    wire [7:0] masked = bus & 8'h35;
    wire [7:0] offset = bus >> 2;
    receiver u_relayed(masked, relayed);
    receiver u_moved(offset, moved);

    wire f0 = bus[4] & 1'b1;
    wire f1 = 1'b0 | bus[5];
    wire f2 = bus[6] ~^ 1'b1;
    wire f3 = bus[7] & 1'b0;
    wire f4 = bus[7] | 1'b1;
    receiver u_flags({3'b0, f4, f3, f2, f1, f0}, flags);

    receiver u_pass_low(bus & 8'h0f, pass_low);
    receiver u_force_high(8'hf0 | bus, force_high);
    receiver u_all_zero(bus & 8'h00, all_zero);
    receiver u_no_gap(bus << 4, no_gap);
    receiver u_no_source(bus >> 8, no_source);
    receiver u_padding({4'b0, bus[3:0] ^ 4'h3}, padding);
    receiver u_signed_wide(narrow ^ 8'shff, signed_wide);
    receiver u_literal_x(full & 8'hxf, literal_x);
endmodule
