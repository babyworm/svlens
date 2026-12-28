// Only the middle bit t is copied twice. The outer lanes originate at s.
module top(input logic a, b, d, x, output logic [5:0] q);
    logic s, t;
    logic [4:0] f;
    always_ff @(posedge a) begin
        s <= d;
        t <= x;
    end
    always_ff @(posedge b) begin
        f <= {{2{s}},t,{2{s}}};
        q <= {f[4:2],f[2:0]};
    end
endmodule
