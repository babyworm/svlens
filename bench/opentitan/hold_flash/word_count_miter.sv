module miter (
    input logic [`WIDTH-1:0] shared,
    input logic [9:0] prev,
    input logic [2:0] state,
    input logic beat,
    input logic [1:0] host_a,
    input logic [1:0] host_b,
    output wire [9:0] da,
    output wire [9:0] db,
    output wire [1:0] ra,
    output wire [1:0] rb,
    output wire donea,
    output wire doneb,
    output wire ia,
    output wire ib,
    output wire ca,
    output wire cb,
    output wire diff,
    output wire advance,
    output wire clear,
    output wire bypass
);
    dut a (
        .shared(shared),
        .prev(prev),
        .state(state),
        .beat(beat),
        .host(host_a),
        .next(da),
        .done(donea),
        .inc(ia),
        .clr(ca),
        .response(ra)
    );
    dut b (
        .shared(shared),
        .prev(prev),
        .state(state),
        .beat(beat),
        .host(host_b),
        .next(db),
        .done(doneb),
        .inc(ib),
        .clr(cb),
        .response(rb)
    );

    assign diff = da != db;
    assign advance = ia && (da == prev + 10'd2);
    assign clear = ca && (prev != 10'd0) && (da == 10'd0);
    assign bypass = donea != doneb;
endmodule
