// A unique case promises nonoverlap. Its address predicates must prove it.
module mask_pair #(
    parameter integer MASK_A = 7, VALUE_A = 1, MASK_B = 7, VALUE_B = 6
) (
    input logic clk_a, clk_b, d, e,
    input logic [2:0] addr,
    output logic q
);
    logic tx_a, tx_b, a1, a2, b1, b2;
    always_ff @(posedge clk_a) begin
        tx_a <= d;
        tx_b <= e;
    end
    always_ff @(posedge clk_b) begin
        a1 <= tx_a;
        b1 <= tx_b;
        a2 <= a1;
        b2 <= b1;
    end

    wire hit_a = (addr & MASK_A[2:0]) == VALUE_A[2:0];
    wire hit_b = (addr & MASK_B[2:0]) == VALUE_B[2:0];
    logic data;
    always_comb begin
        unique case (1'b1)
            hit_a: data = a2;
            hit_b: data = b2;
            default: data = 1'b1;
        endcase
    end
    always_ff @(posedge clk_b) q <= data;
endmodule
