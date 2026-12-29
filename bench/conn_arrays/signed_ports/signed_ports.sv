module driver(input logic [4:0] i, output logic signed [3:0] s,
              output logic [3:0] u, output logic tag);
    assign s = i[3:0];
    assign u = i[3:0];
    assign tag = i[4];
endmodule

module signed_sink #(parameter W=4) (input logic signed [W-1:0] d);
endmodule

module raw_sink #(parameter W=4) (input logic [W-1:0] d);
endmodule

module top(input logic [4:0] i);
    wire signed [3:0] s;
    wire [3:0] u;
    wire tag;
    driver tx(i, s, u, tag);

    raw_sink s_as_u(s);
    signed_sink u_as_s(u);
    raw_sink #(6) s_wider(s);
    signed_sink #(6) u_wider(u);
    raw_sink #(6) s_cast(6'(s));
    signed_sink #(6) u_cast(6'(u));
    raw_sink u_same(u);
    signed_sink s_same(s);
    signed_sink #(6) s_same_wider(s);
    raw_sink #(6) u_same_wider(u);

    // Independent fields. The packet is unpacked before numeric use.
    raw_sink #(7) packet({tag, 6'(s)});
    raw_sink #(5) pair({s, tag});
    signed_sink #(5) field({tag, u});
    raw_sink #(3) low(s[2:0]);
    raw_sink #(3) high(s[3:1]);
    raw_sink all_bits(s[3:0]);

    // An unsigned driver passes through a signed carrier before widening.
    wire signed [3:0] carrier;
    assign carrier = u;
    signed_sink #(6) via_signed(carrier);
    raw_sink #(6) raw_via_signed(carrier);
    signed_sink #(6) cast_via_signed(6'(carrier));
    wire [3:0] bits;
    assign bits = s;
    signed_sink #(6) via_unsigned(bits);
    signed_sink #(6) cast_via_unsigned(6'(bits));
endmodule
