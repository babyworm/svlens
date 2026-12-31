module top(input logic clk_a, input logic clk_b, input logic rst_n,
 input logic req_in, input logic ack_in, input logic [7:0] data_in,
 output logic q, output logic [7:0] data_out);
 logic req_a, ack_b; logic [7:0] data_a;
 always_ff @(posedge clk_a or negedge rst_n) if(!rst_n) begin req_a<=0;data_a<=0;end else begin req_a<=req_in;data_a<=data_in;end
 logic r1,r2,a1,a2,gw; logic [7:0] data_b; assign gw = req_a & data_a[0];
 always_ff @(posedge clk_b or negedge rst_n) if(!rst_n) begin r1<=0;r2<=0;ack_b<=0;data_b<=0;end
  else begin r1<=gw;r2<=r1;ack_b<=ack_in ^ r2; if(r2) data_b<=data_a; end
 always_ff @(posedge clk_a or negedge rst_n) if(!rst_n) begin a1<=0;a2<=0;end else begin a1<=ack_b;a2<=a1;end
 assign q=a2; assign data_out=data_b;
endmodule
