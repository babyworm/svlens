module endpoint(input wire [3:0] d, output wire [3:0] q);
    assign q = d;
endmodule
module wrapper(input wire [7:0] d, output wire [7:0] q);
    endpoint u[2:1](.d(d), .q(q));
endmodule
module top(input wire [7:0] a, output wire [7:0] q);
    wire [7:0] link, bus;
    endpoint s[5:4](.d(a), .q(bus));
    wrapper wrap(bus,link);
    endpoint v[0:1](.d(link), .q(q));
endmodule
