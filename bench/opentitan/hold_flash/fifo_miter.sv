// Both copies start with identical arbitrary storage, including uninitialized words.
module miter(
    input [`WIDTH-1:0] shared,
    input [127:0] previous,
    input [63:0] a, b,
    input advance_a, advance_b,
    output bad, early_diff_0, early_diff_1, load_change_0, load_change_1
);
    wire cnt = `PHASE;
    wire [127:0] da, db, reduced, alternate, early_a, early_b;
    wire [63:0] ca, cb;
    wire req_a, req_b, ready_a, ready_b, slot_a, slot_b;
    wire phase_a, phase_b, cnt_a, cnt_b, reduced_cnt, alt_cnt;
    bank left(.shared(shared), .previous(previous), .cnt(cnt), .live(a), .advance(advance_a),
              .d(da), .completed(ca), .cnt_d(cnt_a), .request(req_a), .ready(ready_a),
              .slot(slot_a), .calc_ack(phase_a));
    bank right(.shared(shared), .previous(previous), .cnt(cnt), .live(b), .advance(advance_b),
               .d(db), .completed(cb), .cnt_d(cnt_b), .request(req_b), .ready(ready_b),
               .slot(slot_b), .calc_ack(phase_b));

    normal original(.cnt(cnt), .storage(previous), .advance(advance_a), .intr_o(1'b0),
                    .request(req_a), .ready(ready_a), .slot(slot_a),
                    .live_low_i(a), .live_high_i(b), .completed_i(ca),
                    .storage_d(reduced), .cnt_d(reduced_cnt));
    normal switched(.cnt(cnt), .storage(previous), .advance(advance_b), .intr_o(1'b1),
                    .request(req_a), .ready(ready_a), .slot(slot_a),
                    .live_low_i(a), .live_high_i(b), .completed_i(ca),
                    .storage_d(alternate), .cnt_d(alt_cnt));
    early control_a(.cnt(cnt), .storage(previous), .advance(advance_a), .intr_o(1'b0),
                    .request(req_a), .ready(ready_a), .slot(slot_a),
                    .live_low_i(a), .live_high_i(b), .completed_i(ca), .storage_d(early_a));
    early control_b(.cnt(cnt), .storage(previous), .advance(advance_a), .intr_o(1'b1),
                    .request(req_a), .ready(ready_a), .slot(slot_a),
                    .live_low_i(a), .live_high_i(b), .completed_i(ca), .storage_d(early_b));

    assign bad = da != db || da != reduced || cnt_a != reduced_cnt ||
                 db != alternate || cnt_b != alt_cnt ||
                 phase_a != cnt || phase_b != cnt || req_a != req_b ||
                 ready_a != ready_b || slot_a != slot_b ||
                 (cnt && ca != cb) || (!cnt && da != previous);
    assign early_diff_0 = (early_a ^ early_b) == {64'b0, {64{1'b1}}};
    assign early_diff_1 = (early_a ^ early_b) == {{64{1'b1}}, 64'b0};
    assign load_change_0 = (da ^ previous) == {64'b0, {64{1'b1}}};
    assign load_change_1 = (da ^ previous) == {{64{1'b1}}, 64'b0};
endmodule
