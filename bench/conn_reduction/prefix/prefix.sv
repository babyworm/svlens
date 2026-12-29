module tap(input wire d, output wire q);
    assign q = d;
endmodule

module top #(parameter integer MODE = 0) (input wire [3:0] d, output wire [3:0] q);
    wire [3:0] a;
    logic [3:0] z;
    tap s0(d[0], a[0]), s1(d[1], a[1]), s2(d[2], a[2]), s3(d[3], a[3]);
    if (MODE == 0) begin : forward
        always_comb begin
            z[0] = a[0];
            for (int i = 1; i < 4; ++i) z[i] = z[i-1] | a[i];
        end
    end else if (MODE == 1) begin : reverse
        always_comb begin
            z[3] = a[3];
            for (int i = 2; i >= 0; i--) z[i] = z[i+1] & a[i];
        end
    end else if (MODE == 2) begin : parity
        always_comb begin
            z[0] = a[0];
            for (int i = 1; i <= 3; i += 1) z[i] = z[i-1] ^ a[i];
        end
    end else if (MODE == 3) begin : unrolled
        always_comb begin
            z[0] = a[0];
            z[1] = z[0] | a[1];
            z[2] = z[1] | a[2];
            z[3] = z[2] | a[3];
        end
    end else if (MODE == 4) begin : overwritten
        always_comb begin
            z = a;
            for (int i = 1; i < 4; i++) z[i] = z[i-1] | a[i];
            z[2] = a[3];
        end
    end else if (MODE == 5) begin : restored
        always_comb begin
            z = a;
            for (int i = 1; i < 4; i++) z[i] = z[i-1] ^ a[i];
            for (int j = 3; j > 0; --j) z[j] = z[j] ^ z[j-1];
        end
    end else if (MODE == 6) begin : first_one
        always_comb begin
            z[0] = a[0];
            for (int i = 1; i < 4; ++i) z[i] = z[i-1] | a[i];
            z = z ^ {z[2:0], 1'b0};
        end
    end else if (MODE == 7) begin : masked
        always_comb begin
            z = '0;
            for (int i = 1; i < 4; i++) z[i] = z[i-1] | a[i];
        end
    end
    tap r0(z[0], q[0]), r1(z[1], q[1]), r2(z[2], q[2]), r3(z[3], q[3]);
endmodule
