module top(input logic clk_a, input logic clk_b, input logic por_n,
 input logic halt, output logic q);
 logic rst_gen_a;
 always_ff @(posedge clk_a or negedge por_n) if(!por_n) rst_gen_a<=0; else rst_gen_a<=halt;
 logic s1,cons_b;
 always_ff @(posedge clk_b or negedge por_n) if(!por_n) s1<=0; else s1<=rst_gen_a;
 always_ff @(posedge clk_b or negedge s1) if(!s1) cons_b<=0; else cons_b<=~cons_b;
 assign q=cons_b;
endmodule
