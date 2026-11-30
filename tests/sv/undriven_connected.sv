module sink(input logic d);
endmodule
module conditional_driver #(parameter DRIVE = 1)(input logic d);
    wire w;
    if (DRIVE) assign w = d;
    sink u(.d(w));
endmodule
interface driven_bus;
    logic value;
    modport writer(output value);
endinterface
module bus_writer(driven_bus.writer bus, input logic d);
    assign bus.value = d;
endmodule
module undriven_connected(input logic clk, input logic d, inout wire pad);
    wire floating;
    logic missing;
    sink a(.d(floating));
    sink b(.d(~missing | floating));
    sink c(.d(implicit_typo));
    logic q;
    always_ff @(posedge clk) q <= d;
    wire w = q;
    logic initialized = 1'b0;
    tri1 pull_high;
    sink from_flop(.d(q));
    sink from_assign(.d(w));
    sink from_init(.d(initialized));
    sink from_pull(.d(pull_high));
    sink external(.d(pad));
    sink literal(.d(1'b1));
    conditional_driver #(0) off(.d(d));
    conditional_driver #(1) on_i(.d(d));
    driven_bus bus();
    bus_writer writer(bus, d);
    sink from_modport(.d(bus.value));
    logic forced;
    initial force forced = d;
    sink from_force(.d(forced));
endmodule
