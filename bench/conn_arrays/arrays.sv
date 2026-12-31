module lane(input wire [3:0] d, output wire [3:0] q);
    assign q = d;
endmodule

module sink #(parameter integer First = 0, Last = 1)
   (input wire [3:0] d [First:Last], output wire [7:0] q);
    assign q = {d[First], d[Last]};
endmodule

module top(input wire clk, sel, input wire [3:0] a, b,
           output wire [7:0] q0, q1, q2, q3, q4, q5, q6, q7);

    // Compare a duplicated generate index with one child per word.
    wire [3:0] block [0:1];
    wire [3:0] clean [0:1];
    for (genvar i = 0; i < 2; ++i) begin : writers
        localparam integer Index = i;
        lane u(Index == 0 ? a : b, block[0]);
        lane v(Index == 0 ? a : b, clean[Index]);
    end
    assign block[1] = b;

    wire [0:3] flip [4:5];
    assign flip[4] = a;
    assign flip[4][1 +: 2] = b[2:1];
    assign flip[5] = b;

    wire [7:4] down [7:6];
    assign down[7] = a;
    assign down[6] = b;
    assign down[6][6 -: 2] = a[1:0];

    wire [3:0] mixed [5:4];
    lane child(a, mixed[4]);
    assign mixed[4][3] = b[0];
    assign mixed[5] = b;

    wire [0:3] parts [4:5];
    assign parts[4][0 +: 2] = a[3:2];
    assign parts[4][3 -: 2] = b[1:0];
    assign parts[5] = b;

    wire [7:4] siblings [7:6];
    assign siblings[7] = a;
    assign siblings[6] = b;

    wire [3:0] switched [0:1];
    assign switched[0] = sel ? a : 4'bz;
    assign switched[0] = sel ? 4'bz : b;
    assign switched[1] = b;

    // The receiver sees the entire array, even when one word has holes.
    wire [3:0] words [0:1];
    lane tx0(a, words[0]);
    assign words[1][3:2] = b[3:2];
    sink arr(words, q0);

    wire [3:0] complete [0:1];
    lane tx1(a ^ 4'h1, complete[0]), tx2(b ^ 4'h2, complete[1]);
    sink good(complete, q1);

    wire [0:3] rev [5:4];
    lane tx3(b ^ 4'h3, rev[4]);
    assign rev[5][0] = a[3];
    assign rev[5][3] = a[0];
    sink #(5, 4) descending(rev, q2);

    wire [0:3] rev_full [5:4];
    lane tx4(a ^ 4'h4, rev_full[5]), tx5(b ^ 4'h5, rev_full[4]);
    sink #(5, 4) desc_good(rev_full, q3);

    wire [3:0] skipped [2];
    wire [3:0] populated [2];
    for (genvar i = 0; i < 2; ++i) begin : fill
        localparam integer Index = i;
        if (Index == 1) begin : active
            lane u(b ^ 4'h6, skipped[Index]);
        end
        lane v(Index == 0 ? (a ^ 4'h7) : (b ^ 4'h8), populated[Index]);
    end
    sink missing(skipped, q4);
    sink generated(populated, q5);

    // Actual [4:5] maps to formal [0:1] in declaration order.
    wire [3:0] shifted [4:5];
    lane tx6(a ^ 4'h9, shifted[4]);
    assign shifted[5][1:0] = b[1:0];
    sink offset(shifted, q6);

    wire [3:0] shifted_full [4:5];
    lane tx7(a ^ 4'ha, shifted_full[4]), tx8(b ^ 4'hb, shifted_full[5]);
    sink offset_good(shifted_full, q7);
endmodule
