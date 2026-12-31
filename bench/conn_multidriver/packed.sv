typedef struct packed {
    logic [3:0] tag;
    logic [3:0] data;
} word_t;

typedef union packed {
    logic [3:0] id;
    logic [3:0] raw;
} tag_t;
typedef struct packed {
    tag_t tag;
    logic [3:0] data;
} packet_t;

module lane(input wire [3:0] d, output wire [3:0] q);
    assign q = d;
endmodule

module mux_lane(input wire [3:0] d, input wire sel, output logic [1:0][3:0] q);
    always_comb begin
        q = 'z;
        q[sel] = d;
    end
endmodule

module split(input wire [3:0] d, output wire [4:5][3:0] q);
    assign q[4] = d;
endmodule

module top(input wire clk, sel, input wire [3:0] a, b);
    wire [1:0][3:0] desc;
    lane da(a, desc[1]), db(b, desc[1]), dc(a, desc[0]);

    wire [0:1][0:3] asc;
    lane aa(a, asc[1]), ab(b, asc[1]), ac(a, asc[0]);

    wire [4:5][2:5] inner_up;
    assign inner_up = {a, b};
    assign inner_up[4][3 +: 2] = b[1:0];

    wire [3:2][7:4] inner_down;
    assign inner_down = {a, b};
    assign inner_down[2][6 -: 2] = a[1:0];

    wire [3:0][1:0] outer_down;
    assign outer_down[0 +: 2] = a;
    assign outer_down[2 -: 2] = b;
    assign outer_down[3] = b[1:0];

    wire [4:7][0:1] outer_up;
    lane oa(a, outer_up[4 +: 2]), ob(b, outer_up[6 -: 2]);
    assign outer_up[7] = a[1:0];

    wire word_t hdr;
    lane ta(a, hdr.tag), tb(b, hdr.tag), tc(a, hdr.data);

    wire packet_t aliases;
    assign aliases.tag.id = a;
    assign aliases.tag.raw = b;
    assign aliases.data = b;

    wire packet_t independent;
    assign independent.tag.id = a;
    assign independent.data = b;

    wire [5:12][0:0] single_lane;
    assign single_lane = {a, b};
    assign single_lane[5] = b[0];

    wire word_t subfield;
    assign subfield = {a, b};
    assign subfield.data[2:1] = a[1:0];

    wire [4:5][3:0] wrapped;
    split source(a, wrapped);
    lane collide(b, wrapped[4]), refill(b, wrapped[5]);

    wire [1:0][3:0] generated;
    for (genvar k=0; k<2; ++k) begin : gen
        localparam integer Lane = k;
        lane u(Lane == 0 ? a : b, generated[0]);
    end
    assign generated[1] = a;

    wire [1:0][3:0] separate;
    for (genvar k=0; k<2; ++k) begin : clean
        localparam integer Lane = k;
        lane u(Lane == 0 ? a : b, separate[Lane]);
    end

    wire word_t fields;
    lane app(a, fields.data), info(b, fields.tag);

    wire [1:0][3:0] inner_clean;
    assign inner_clean[0][0 +: 2] = a[1:0];
    assign inner_clean[1][0 +: 2] = b[1:0];
    assign inner_clean[0][3 -: 2] = b[3:2];
    assign inner_clean[1][3 -: 2] = a[3:2];

    wire [0:3][1:0] outer_clean;
    lane sa(a, outer_clean[0 +: 2]), sb(b, outer_clean[3 -: 2]);

    wire [4:5][3:0] partial_clean;
    split upstream(a, partial_clean);
    lane complement(b, partial_clean[5]);

    wire [1:0][3:0] switched;
    mux_lane m0(a, sel, switched), m1(b, !sel, switched);
endmodule
