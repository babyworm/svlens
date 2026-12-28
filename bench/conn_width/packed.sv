// The producer and every consumer are 8 bits wide. Check the intervening wiring.
module producer(input wire [7:0] d, output wire [7:0] q);
    assign q = d;
endmodule

module consumer(input wire [7:0] i, output wire [7:0] q);
    assign q = i;
endmodule

module relay(input wire [7:0] i, output wire [7:0] q);
    wire [3:0] tmp = i;
    assign q = {tmp, 4'b0};
endmodule

module packed_casts(input wire [7:0] d, output wire [7:0] padded, shifted, repeated,
                    sliced, restored, swapped, ascending, reversed, implicit_loss,
                    cast_alias, cast_inside, wrapped, recovered, recovered_swap,
                    split, upper, field, partial, hole, padded_field);
    wire [7:0] a;
    wire [0:7] b;
    producer tx(d, a);
    producer rev(d, b);
    consumer u_padded({4'b0, 4'(a)}, padded);
    consumer u_shifted({4'(a), 4'b0}, shifted);
    consumer u_repeated({2{4'(a)}}, repeated);
    consumer u_sliced({4'b0, a[3:0]}, sliced);
    consumer u_restored({a[7:4], 4'(a)}, restored);
    consumer u_swapped({4'(a), a[7:4]}, swapped);
    consumer u_ascending({2'b0, {4'(b), 2'b0}}, ascending);
    consumer u_reversed({b[0:3], 4'(b)}, reversed);

    wire [7:0] copy = a;
    wire [3:0] tmp = copy;
    wire [7:0] widened = tmp;
    wire [7:0] rejoined = {a[7:4], tmp};
    wire [7:0] nested = {2'b0, 4'(a), 2'b0};
    wire [7:0] relay_out;
    relay bridge(a, relay_out);
    consumer u_implicit_loss(widened, implicit_loss);
    consumer u_cast_alias({4'b0, 4'(copy)}, cast_alias);
    consumer u_cast_inside(nested, cast_inside);
    consumer u_wrapped(relay_out, wrapped);
    consumer u_recovered(rejoined, recovered);
    consumer u_recovered_swap({tmp, copy[7:4]}, recovered_swap);

    wire [3:0] high_lane, low_lane;
    assign {high_lane, low_lane} = a;
    wire [7:0] low_field = {4'b0, a[3:0]};
    consumer u_split({4'b0, low_lane}, split);
    consumer u_upper({4'b0, high_lane}, upper);
    consumer u_field(low_field, field);
    consumer u_partial({6'b0, tmp[1:0]}, partial);
    consumer u_hole({a[7:6], 2'b0, a[3:0]}, hole);
    consumer u_padded_field({4'b0, 4'(low_field)}, padded_field);
endmodule
