module controls(input logic [1:0] c, output wire [1:0] q);
    assign q = c;
endmodule

module receiver(input wire [7:0] d, output wire [7:0] q);
    assign q = d;
endmodule

module top(input logic [7:0] a, b, input logic [1:0] c, output wire [7:0] q);
    wire [1:0] s;
    controls sel(c, s);
    wire [7:0] data = {s[0] ? a[7:6] : b[7:6],
                       s[1] ? a[5:2] : b[5:2],
                       s[0] ? a[1:0] : b[1:0]};
    receiver r(data, q);
endmodule
