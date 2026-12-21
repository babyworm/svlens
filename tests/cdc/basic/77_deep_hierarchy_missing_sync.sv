// Test 77: unsynchronized crossing 41 hierarchy levels below the top
// Expected: 1 VIOLATION, 1 crossing, exit 1
// Regression: the connectivity walk used to stop descending at
// ancestor-chain depth 32, so a crossing below that depth vanished
// from the report with exit 0. 40 wrapper levels put the leaf
// well past the old cap.

module deep_missing_leaf (
    input  logic clk_a, input logic clk_b, input logic rst_n,
    input  logic data_in, output logic q
);
    logic q_a, q_b;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) q_a <= 1'b0; else q_a <= data_in;
    // Direct cross-domain sample, no synchronizer: VIOLATION.
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) q_b <= 1'b0; else q_b <= q_a;
    assign q = q_b;
endmodule

module deep_missing_wrap_0 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_leaf u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_1 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_0 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_2 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_1 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_3 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_2 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_4 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_3 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_5 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_4 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_6 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_5 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_7 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_6 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_8 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_7 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_9 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_8 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_10 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_9 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_11 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_10 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_12 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_11 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_13 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_12 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_14 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_13 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_15 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_14 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_16 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_15 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_17 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_16 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_18 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_17 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_19 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_18 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_20 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_19 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_21 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_20 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_22 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_21 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_23 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_22 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_24 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_23 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_25 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_24 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_26 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_25 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_27 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_26 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_28 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_27 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_29 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_28 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_30 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_29 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_31 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_30 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_32 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_31 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_33 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_32 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_34 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_33 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_35 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_34 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_36 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_35 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_37 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_36 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_38 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_37 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_missing_wrap_39 (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_38 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
               .data_in(data_in), .q(q));
endmodule

module deep_hierarchy_missing_sync (input logic clk_a, input logic clk_b,
    input logic rst_n, input logic data_in, output logic q);
    deep_missing_wrap_39 u (.clk_a(clk_a), .clk_b(clk_b), .rst_n(rst_n),
                        .data_in(data_in), .q(q));
endmodule
