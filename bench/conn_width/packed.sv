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
                    split, upper, field, partial, hole, padded_field,
                    comb_implicit, comb_cast, comb_pack, comb_packed_cast, comb_signed,
                    comb_join, comb_swap, comb_slice, comb_partial, comb_hole,
                    twice, twice_rev, twice_signed, twice_signed_rev,
                    cast_twice, cast_rev, cast_signed, cast_signed_rev, last_cast,
                    recover_middle, move_middle, recover_all, move_all, middle_gap,
                    select_first, select_last, select_after, shuffle);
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

    logic [3:0] comb_tmp, selected;
    logic [0:3] comb_rev;
    wire [3:0] limited = a;
    logic [7:0] packed_low, packed_cast, joined;
    always_comb comb_tmp = a;
    always_comb comb_rev = 4'(b);
    always_comb packed_low = {limited, 4'b0};
    always_comb packed_cast = {4'b0, 4'(a)};
    always_comb joined = {a[7:4], comb_tmp};
    always_comb selected = a[3:0];
    consumer u_comb_implicit({4'b0, comb_tmp}, comb_implicit);
    consumer u_comb_cast({comb_rev, 4'b0}, comb_cast);
    consumer u_comb_pack(packed_low, comb_pack);
    consumer u_comb_packed_cast(packed_cast, comb_packed_cast);

    wire signed [0:7] signed_bus;
    logic signed [0:3] sign_low;
    logic signed [7:0] sign_ext;
    producer sg(d, signed_bus);
    always_comb sign_low = signed_bus;
    always_comb sign_ext = sign_low;
    consumer u_comb_signed(sign_ext, comb_signed);

    consumer u_comb_join(joined, comb_join);
    consumer u_comb_swap({comb_rev, b[0:3]}, comb_swap);
    consumer u_comb_slice({4'b0, selected}, comb_slice);
    consumer u_comb_partial({6'b0, comb_tmp[1:0]}, comb_partial);
    consumer u_comb_hole({a[7:6], 2'b0, comb_tmp}, comb_hole);

    wire signed [7:0] c;
    producer sd(d, c);
    wire [5:0] step6 = a;
    wire [5:0] step_copy = step6;
    wire [3:0] step4 = step_copy;
    wire [0:5] rev6 = b;
    wire [0:3] rev4 = rev6;
    wire signed [5:0] signed6 = c;
    wire signed [3:0] signed4 = signed6;
    wire signed [0:5] asc6 = signed_bus;
    wire signed [0:3] asc4 = asc6;
    consumer u_twice({4'b0, step4}, twice);
    consumer u_twice_rev({4'b0, rev4}, twice_rev);
    consumer u_twice_signed({4'b0, signed4}, twice_signed);
    consumer u_twice_signed_rev({4'b0, asc4}, twice_signed_rev);

    wire [5:0] sized6 = 6'(a);
    wire [3:0] sized4 = 4'(sized6);
    wire [0:5] sized_rev6 = 6'(b);
    wire [0:3] sized_rev4 = 4'(sized_rev6);
    wire signed [5:0] sc6 = 6'(c);
    wire signed [3:0] sc4 = 4'(sc6);
    wire signed [0:5] sc_rev6 = 6'(signed_bus);
    wire signed [0:3] sc_rev4 = 4'(sc_rev6);
    consumer u_cast_twice({4'b0, sized4}, cast_twice);
    consumer u_cast_rev({4'b0, sized_rev4}, cast_rev);
    consumer u_cast_signed({4'b0, sc4}, cast_signed);
    consumer u_cast_signed_rev({4'b0, sc_rev4}, cast_signed_rev);
    consumer u_last_cast({4'b0, 4'(step6)}, last_cast);

    consumer u_recover_middle({2'b0, a[5:4], step4}, recover_middle);
    consumer u_move_middle({b[2:3], 2'b0, rev4}, move_middle);
    consumer u_recover_all({a[7:4], step4}, recover_all);
    consumer u_move_all({rev4, b[0:3]}, move_all);
    consumer u_middle_gap({c[7:6], 2'b0, signed4}, middle_gap);

    wire [5:0] field6 = a[5:0];
    wire [3:0] field4 = field6;
    wire [5:0] permuted = {step6[2:0], step6[5:3]};
    wire [3:0] permuted4 = permuted;
    consumer u_select_first({4'b0, field4}, select_first);
    consumer u_select_last({4'b0, step6[3:0]}, select_last);
    consumer u_select_after({6'b0, step4[1:0]}, select_after);
    consumer u_shuffle({4'b0, permuted4}, shuffle);
endmodule
