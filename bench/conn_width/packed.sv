// The producer and every consumer are 8 bits wide. Check the intervening wiring.
module producer(input wire [7:0] d, output wire [7:0] q);
    assign q = d;
endmodule

module consumer(input wire [7:0] i, output wire [7:0] q);
    assign q = i;
endmodule

module packed_casts(input wire [7:0] d, output wire [7:0] padded, shifted, repeated,
                    sliced, restored, swapped, ascending, reversed);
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
endmodule
