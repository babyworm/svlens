module top(input logic clk_a, input logic clk_b, input logic rst_n, input logic d, input logic d2, output logic q);
 logic qa, qb;
 always_ff @(posedge clk_a or negedge rst_n) if(!rst_n) begin qa<=0; qb<=0; end else begin qa<=d; qb<=d2; end
 logic s1,s2,cons_b;
 always_ff @(posedge clk_b or negedge rst_n) if(!rst_n) begin s1<=0;s2<=0;end else begin s1<=qa;s2<=s1;end
 always_ff @(posedge clk_b or negedge qa) if(!qa) cons_b<=0; else cons_b<=~cons_b;
 assign q=s2 ^ cons_b;
endmodule
