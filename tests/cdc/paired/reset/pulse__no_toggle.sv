module top(input logic clk_a, input logic clk_b, input logic rst_n,
 input logic pulse_in, output logic q);
 logic tog_a;
 always_ff @(posedge clk_a or negedge rst_n) if(!rst_n) tog_a<=0; else if(pulse_in) tog_a<=~tog_a;
 logic p_a,s1,s2,s3;
 always_ff @(posedge clk_a or negedge rst_n) if(!rst_n) p_a<=0; else p_a<=pulse_in;
 always_ff @(posedge clk_b or negedge rst_n) if(!rst_n) begin s1<=0;s2<=0;s3<=0;end else begin s1<=p_a;s2<=s1;s3<=s2;end
 assign q=s2 ^ s3;
endmodule
