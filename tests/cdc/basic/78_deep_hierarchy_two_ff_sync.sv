// Test 78: proper 2-FF synchronizer 41 hierarchy levels below the top
// Expected: 0 violations, 1 INFO (two_ff), 1 crossing, exit 0
// Regression: the connectivity walk used to stop descending at
// ancestor-chain depth 32, so a crossing below that depth vanished
// from the report with exit 0. 40 wrapper levels put the leaf
// well past the old cap.

module deep_sync_leaf (
    input  logic clk_a, input logic clk_b, input logic rst_n,
    input  logic data_in, output logic q
);
    logic q_a, s1, s2;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) q_a <= 1'b0; else q_a <= data_in;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin s1 <= 1'b0; s2 <= 1'b0; end
        else begin s1 <= q_a; s2 <= s1; end
    assign q = s2;
endmodule

module deep_sync_wrap_0 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_leaf u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_1 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_0 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_2 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_1 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_3 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_2 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_4 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_3 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_5 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_4 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_6 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_5 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_7 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_6 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_8 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_7 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_9 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_8 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_10 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_9 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_11 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_10 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_12 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_11 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_13 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_12 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_14 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_13 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_15 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_14 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_16 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_15 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_17 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_16 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_18 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_17 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_19 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_18 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_20 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_19 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_21 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_20 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_22 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_21 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_23 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_22 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_24 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_23 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_25 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_24 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_26 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_25 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_27 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_26 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_28 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_27 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_29 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_28 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_30 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_29 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_31 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_30 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_32 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_31 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_33 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_32 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_34 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_33 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_35 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_34 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_36 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_35 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_37 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_36 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_38 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_37 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_sync_wrap_39 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_38 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_hierarchy_two_ff_sync (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_sync_wrap_39 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
                        .data_in(data_in), .q(q));
endmodule
