module ctrl_miter (
    input logic [`SHARED_W-1:0] shared,
    input logic [1:0] host_a,
    input logic [1:0] host_b,
    output wire diff_rd_done,
    output wire diff_erase_done,
    output wire diff_prog_st,
    output wire diff_prog_err,
    output wire diff_addr_cnt,
    output wire diff_seed_cnt,
    output wire diff_validate,
    output wire diff_err_sts,
    output wire diff_any_blocked,
    output wire diff_prog_done,
    output wire diff_ctrl_rsp
);
    wire rd_a, rd_b;
    wire er_a, er_b;
    wire pst_a, pst_b;
    wire perr_a, perr_b;
    wire [2:0] ac_a, ac_b;
    wire [1:0] sc_a, sc_b;
    wire val_a, val_b;
    wire [3:0] es_a, es_b;
    wire pd_a, pd_b;
    wire [1:0] rsp_a, rsp_b;

    ctrl_dut u_a (
        .shared(shared),
        .host(host_a),
        .rd_done(rd_a),
        .erase_done(er_a),
        .prog_st_d(pst_a),
        .prog_err(perr_a),
        .addr_cnt_d(ac_a),
        .seed_cnt_d(sc_a),
        .validate_d(val_a),
        .err_sts_d(es_a),
        .prog_done(pd_a),
        .ctrl_rsp(rsp_a)
    );
    ctrl_dut u_b (
        .shared(shared),
        .host(host_b),
        .rd_done(rd_b),
        .erase_done(er_b),
        .prog_st_d(pst_b),
        .prog_err(perr_b),
        .addr_cnt_d(ac_b),
        .seed_cnt_d(sc_b),
        .validate_d(val_b),
        .err_sts_d(es_b),
        .prog_done(pd_b),
        .ctrl_rsp(rsp_b)
    );

    assign diff_rd_done = rd_a != rd_b;
    assign diff_erase_done = er_a != er_b;
    assign diff_prog_st = pst_a != pst_b;
    assign diff_prog_err = perr_a != perr_b;
    assign diff_addr_cnt = ac_a != ac_b;
    assign diff_seed_cnt = sc_a != sc_b;
    assign diff_validate = val_a != val_b;
    assign diff_err_sts = es_a != es_b;
    assign diff_any_blocked = diff_rd_done | diff_erase_done | diff_prog_st |
                              diff_prog_err | diff_addr_cnt | diff_seed_cnt |
                              diff_validate | diff_err_sts;
    assign diff_prog_done = pd_a != pd_b;
    assign diff_ctrl_rsp = rsp_a != rsp_b;
endmodule
