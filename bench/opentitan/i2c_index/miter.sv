// In each 7-bit group, offsets 0..3 are bit_idx and 4..6 are bit_index.
module miter(
    input [20:0] idx, toggle,
    input [2:0] expected,
    input sleep_en,
    input [46:0] previous,
    input [`WIDTH-1:0] other,
    output witness, forbidden, retained
);
    wire [2:0] ia, ib;
    wire [46:0] ma, mb;
    slice a(.idx(idx), .other(other), .previous(previous), .sleep_en(sleep_en), .irq(ia), .mio(ma));
    slice b(.idx(idx ^ toggle), .other(other), .previous(previous), .sleep_en(sleep_en), .irq(ib), .mio(mb));
    assign retained = (ma == previous);
    assign witness = (&(ma ^ mb)) && ((ia ^ ib) == expected);
    wire [2:0] host;
    for (genvar i = 0; i < 3; ++i) begin
        assign host[i] = |toggle[7*i+4+:3];
    end
    // IRQ changes require that bank's host counter. MIO ignores target bit 3.
    assign forbidden = (|((ia ^ ib) & ~host)) ||
                       (!(|(toggle & {3{7'b1110111}})) && ma != mb);
endmodule
