module miter (
    input [11:0] otp_q,
    input [7:0] gate_q,
    input [703:0] data_q,
    input [`OTP_BITS-1:0] otp_free,
    output [11:0] otp_d,
    output buffer_reg_en, gate_changed, data_changed, otp_update, otp_stable,
    input [5:0] rom_q,
    input [4:0] cmp_q, state_q,
    input first_q, second_q, matches_q, rom_tick, pwr_tick,
    input [`ROM_BITS-1:0] rom_free,
    input [`PWR_BITS-1:0] pwr_free,
    output [11:0] rom_edge,
    input [5:0] take_new,
    output [5:0] sampled_q,
    output [12:0] sampled_edge,
    output sampled_first, decode_ok, early_done, mixed_next_invariant,
    output [4:0] cmp_d,
    output compare_done, matches_changed, matches_d, invariant, next_invariant, settled, receiver_changed
);
    wire [7:0] gate_d;
    wire [703:0] data_d;
    otp u_otp (.free_bits(otp_free), .otp_q, .gate_q, .data_q, .otp_d, .gate_d, .data_d, .buffer_reg_en);
    assign gate_changed = gate_q != gate_d;
    assign data_changed = data_q != data_d;
    assign otp_update = gate_changed || data_changed || buffer_reg_en;
    assign otp_stable = !otp_update;

    wire [5:0] rom_d;
    wire first_d, second_d;
    rom u_rom (.free_bits(rom_free), .rom_q, .cmp_q, .matches_q, .first_q, .second_q,
               .rom_d, .cmp_d, .matches_d, .first_d, .second_d, .compare_done);

    assign rom_edge = {rom_q, rom_d};

    // After overlapping resets, each downstream done implies upstream completion.
    function automatic logic ordered(input logic [5:0] r, input logic [4:0] c, input logic f, s);
        ordered = (!s || f) && (!f || r == 6'b001100) &&
                  (r != 6'b001100 || c == 5'b11001);
    endfunction
    assign invariant = ordered(rom_q, cmp_q, first_q, second_q);
    assign next_invariant = ordered(rom_tick ? rom_d : rom_q, rom_tick ? cmp_d : cmp_q,
                                   pwr_tick ? first_d : first_q, pwr_tick ? second_d : second_q);
    assign matches_changed = matches_d != matches_q;
    assign settled = compare_done && (cmp_d == 5'b11001) && (matches_q == matches_d);

    // Each bit may independently present its old or new value to the first stage.
    assign sampled_q = (rom_q & ~take_new) | (rom_d & take_new);
    rom u_sample (.free_bits(rom_free), .rom_q(sampled_q), .cmp_q, .matches_q, .first_q, .second_q,
                  .first_d(sampled_first));
    assign sampled_edge = {rom_edge, sampled_first};
    assign decode_ok = (first_d == (rom_q == 6'b001100)) && (second_d == first_q);
    assign early_done = sampled_first && (rom_d != 6'b001100);
    wire first_next = rom_tick ? sampled_first : first_d;
    assign mixed_next_invariant = ordered(rom_tick ? rom_d : rom_q, rom_tick ? cmp_d : cmp_q,
                                         pwr_tick ? first_next : first_q, pwr_tick ? second_d : second_q);

    // Hold all other FFs and pins equal while changing the unsynchronized payload.
    wire [4:0] lo_d, hi_d;
    pwr u_lo (.free_bits(pwr_free), .state_q, .second_q, .good(1'b0), .state_d(lo_d));
    pwr u_hi (.free_bits(pwr_free), .state_q, .second_q, .good(1'b1), .state_d(hi_d));
    assign receiver_changed = lo_d != hi_d;
endmodule
