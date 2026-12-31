module top(input logic clk_a, input logic clk_b, input logic por_n,
 input logic halt, output logic q);
 logic rst_gen_a;
 always_ff @(posedge clk_a or negedge por_n) if(!por_n) rst_gen_a<=0; else rst_gen_a<=halt;
 logic s1,s2,cons_b,cons2_b;
 always_ff @(posedge clk_b or negedge por_n) if(!por_n) begin s1<=0;s2<=0;end else begin s1<=rst_gen_a;s2<=s1;end
 always_ff @(posedge clk_b or negedge por_n) if(!por_n) cons_b<=0; else if(!s2) cons_b<=0; else cons_b<=~cons_b;
 always_ff @(posedge clk_b or negedge rst_gen_a) if(!rst_gen_a) cons2_b<=0; else cons2_b<=~cons2_b;
 assign q=cons_b ^ cons2_b;
endmodule
