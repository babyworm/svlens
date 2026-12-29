module top(input logic src, dst, input logic [7:0] din, output logic [5:0] a_q, b_q);
    logic [1:0] common_q, first_q, second_q, value_q;
    typedef struct packed {
        logic [1:0] payload;
        logic [1:0] owner;
        logic [1:0] status;
    } view_t;
    view_t a, b;

    always_ff @(posedge src) begin
        common_q <= din[1:0];
        first_q <= din[3:2];
        second_q <= din[5:4];
        value_q <= din[7:6];
    end
    always_comb begin
        a = '0;
        a.status = common_q;
        b = a;
        a.owner = first_q;
        if (first_q == 2'b01) a.payload = value_q;
        b.owner = second_q;
        if (second_q == 2'b10) b.payload = value_q;
    end
    always_ff @(posedge dst) begin
        a_q <= a;
        b_q <= b;
    end
endmodule
