module sync2(input logic clk, input logic rst_n, input logic d, output logic q);
 logic s1,s2;
 always_ff @(posedge clk or negedge rst_n) if(!rst_n) begin s1<=0;s2<=0;end else begin s1<=d;s2<=s1;end
 assign q=s2;
endmodule
module sync1(input logic clk, input logic rst_n, input logic d, output logic q);
 logic s1;
 always_ff @(posedge clk or negedge rst_n) if(!rst_n) s1<=0; else s1<=d;
 assign q=s1;
endmodule
module top(input logic clk_a, input logic clk_b, input logic clk_c,
 input logic rst_n, input logic d, output logic q);
 logic qa,synced_b;
 always_ff @(posedge clk_a or negedge rst_n) if(!rst_n) qa<=0; else qa<=d;
 logic cons_b,qc;
 sync2 u_ab(.clk(clk_a),.rst_n(rst_n),.d(qa),.q(synced_b));
 always_ff @(posedge clk_b or negedge rst_n) if(!rst_n) cons_b<=0; else cons_b<=synced_b;
 sync2 u_bc(.clk(clk_c),.rst_n(rst_n),.d(synced_b),.q(qc));
 assign q=qc ^ cons_b;
endmodule
