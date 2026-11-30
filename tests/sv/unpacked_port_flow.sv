module up_src(output logic [7:0] o);
    assign o = 8'h5a;
endmodule
module up_sink(input logic [7:0] i);
endmodule
module up_word_sink(input logic [7:0] i [0:1]);
endmodule
module up_word_src(output logic [7:0] o [0:1]);
    assign o = '{default:8'h5a};
endmodule
module up_pass(input logic [0:7] d [4:3], output logic [7:0] q [-1:0]);
    assign q = d;
endmodule
module up_pick(input logic [7:0] d [6:7], output logic [7:0] q);
    assign q = d[3'd7];
endmodule

module up_bit(input logic [2:9] d [5:6], output logic q);
    assign q = d[5][2];
endmodule
module up_bit_sink(input logic i);
endmodule

module unpacked_port_flow;
    logic [7:0] a, b;
    up_src u_a(a), u_b(b);

    // The leftmost element is first even across opposite, nonzero bounds.
    logic [7:0] words [1:2], passed [9:8];
    assign words = '{{a[3:0], b[7:4]}, b};
    up_pass u_pass(words, passed);
    up_sink u_first(passed[4'd9]), u_last(passed[8]);
    up_word_sink u_words(words);

    logic [7:0] driven [-2:-1], picked;
    assign driven[-2] = a;
    assign driven[-1] = b;
    up_pick u_pick(driven, picked);
    up_sink u_picked(picked);
    logic bit_out;
    up_bit u_bit(driven, bit_out);
    up_bit_sink u_high(bit_out);

    // The pattern is the port actual. Key 3 names the rightmost formal.
    logic [7:0] keyed [2], repeated [2];
    up_pass u_keyed('{3:b, default:a}, keyed);
    up_pass u_repeated('{2{a}}, repeated);
    up_sink u_key0(keyed[0]), u_key1(keyed[1]);
    up_sink u_rep0(repeated[0]), u_rep1(repeated[1]);

    logic [7:0] entire [2], copied [2];
    up_word_src u_whole(entire);
    up_pass u_copy(entire, copied);
    up_word_sink u_whole_sink(copied);
    up_sink u_one(copied[1]);

    logic [7:0] guarded [2];
    logic [7:0] index;
    up_src u_index(index);
    up_sink u_dynamic(keyed[index]);
    logic [7:0] keyed_asc [6:7];
    always_comb keyed_asc = '{7:b, default:a};
    up_sink u_asc0(keyed_asc[6]), u_asc1(keyed_asc[7]);
    always_comb begin
        if (index[0]) guarded = '{a, b};
        else guarded = '{default:'0};
    end
    up_sink u_guard0(guarded[0]), u_guard1(guarded[1]);
endmodule
