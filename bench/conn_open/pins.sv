module producer(
    input wire d,
    output wire [1:0] payload,
    output wire ready
);
    assign payload = {d, ~d};
    assign ready = d;
endmodule

module open_pins(
    input wire d,
    output wire [1:0] payload, kept, partial, tail,
    output wire ready, slot
);
    producer u_named(
        .ready(),       // TODO: handle backpressure.
        .d(d),
        .payload( )     // Unused in this mode.
    );
    producer u_missed(
        .payload(kept),
        .d(d)
    );
    producer u_slot(d,,slot);
    producer u_tail(d, tail);
    producer u_short(.d, .payload, .ready);
    producer u_mix(.payload(partial), .ready(), .*);
endmodule

module wildcard_pins(
    input wire d,
    output wire [1:0] payload,
    output wire ready
);
    producer u_auto(.*);
endmodule

module flags(output wire ack, output wire busy);
    assign ack = 1'b1;
    assign busy = 1'b0;
endmodule

module edge_slots(output wire last, first);
    flags u_left(,last);
    flags u_right(first, );
    flags u_empty();
endmodule

`define OPEN_BUSY .busy()
`define OPEN_ARG(PIN) .PIN()
`define FLAGS_PAIR(NAME) flags NAME(.ack(), .busy())
`define OMIT_PINS(NAME) flags NAME()
`define EMPTY_PIN(NAME, DATA) flags NAME(, DATA)
`define OMIT_BUSY flags u_inside(.ack())
`define JOIN_PIN(PREFIX) .PREFIX``sy()

module macro_pins(output wire slot);
    flags u_body(.ack(), `OPEN_BUSY);
    flags u_arg(`OPEN_ARG(ack), .busy());
    `FLAGS_PAIR(u_pair);
    `OMIT_PINS(u_omit);
    `EMPTY_PIN(u_slot, slot);
    `OMIT_BUSY;
    flags u_pasted(.ack(), `JOIN_PIN(bu));
endmodule
