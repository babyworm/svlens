module miter(
    input [`WIDTH-1:0] shared,
    input [63:0] previous, a, b,
    input advance_a, advance_b,
    output bad, early_diff, load_change
);
    wire cnt = `PHASE;
    wire [63:0] da, db, ca, cb, reduced, alternate, early_a, early_b;
    wire req_a, req_b, flash_req, flash_ack, ready_a, ready_b, cnt_a, cnt_b, reduced_cnt, alt_cnt;
    bank left(.shared(shared), .previous(previous), .cnt(cnt), .live(a), .advance(advance_a),
              .d(da), .completed(ca), .cnt_d(cnt_a), .request(req_a), .ready(ready_a),
              .req(flash_req), .ack(flash_ack));
    bank right(.shared(shared), .previous(previous), .cnt(cnt), .live(b), .advance(advance_b),
               .d(db), .completed(cb), .cnt_d(cnt_b), .request(req_b), .ready(ready_b));

    wire blocked = flash_req && flash_ack;
    normal original(.cnt(cnt), .mask_q(previous), .advance(advance_a), .intr_o(1'b0),
                    .request(req_a), .blocked(blocked), .live_low_i(a), .live_high_i(b),
                    .completed_i(ca), .mask_q_d(reduced), .cnt_d(reduced_cnt));
    normal switched(.cnt(cnt), .mask_q(previous), .advance(advance_b), .intr_o(1'b1),
                    .request(req_a), .blocked(blocked), .live_low_i(a), .live_high_i(b),
                    .completed_i(ca), .mask_q_d(alternate), .cnt_d(alt_cnt));
    early control_a(.cnt(cnt), .mask_q(previous), .advance(advance_a), .intr_o(1'b0),
                    .request(req_a), .blocked(blocked), .live_low_i(a), .live_high_i(b),
                    .completed_i(ca), .mask_q_d(early_a));
    early control_b(.cnt(cnt), .mask_q(previous), .advance(advance_a), .intr_o(1'b1),
                    .request(req_a), .blocked(blocked), .live_low_i(a), .live_high_i(b),
                    .completed_i(ca), .mask_q_d(early_b));

    assign bad = da != db || da != reduced || cnt_a != reduced_cnt ||
                 db != alternate || cnt_b != alt_cnt ||
                 ready_a != cnt || ready_b != cnt || req_a != req_b ||
                 (cnt && ca != cb) || (!cnt && da != previous);
    assign early_diff = &(early_a ^ early_b);
    assign load_change = &(da ^ previous);
endmodule
