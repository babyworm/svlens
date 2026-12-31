module top(input logic wr_clk, input logic rd_clk, input logic rst_n,
 input logic wr_en, input logic rd_en, output logic [3:0] q);
 logic [3:0] wbin,wgray,rbin,rgray;
 logic [3:0] wbin_n,wgray_n,rbin_n,rgray_n;
 assign wbin_n = wbin + {3'b0,wr_en}; assign wgray_n = (wbin_n>>1) ^ wbin_n;
 assign rbin_n = rbin + {3'b0,rd_en}; assign rgray_n = (rbin_n>>1) ^ rbin_n;
 always_ff @(posedge wr_clk or negedge rst_n) if(!rst_n) begin wbin<=0;wgray<=0;end else begin wbin<=wbin_n;wgray<=wgray_n;end
 always_ff @(posedge rd_clk or negedge rst_n) if(!rst_n) begin rbin<=0;rgray<=0;end else begin rbin<=rbin_n;rgray<=rgray_n;end
 logic [3:0] ws1,ws2,rs1,rs2;
 always_ff @(posedge rd_clk or negedge rst_n) if(!rst_n) begin ws1<=0;ws2<=0;end else begin ws1<=wgray;ws2<=ws1 ^ {3'b0,rd_en};end
 always_ff @(posedge wr_clk or negedge rst_n) if(!rst_n) begin rs1<=0;rs2<=0;end else begin rs1<=rgray;rs2<=rs1;end
 assign q=ws2 ^ rs2;
endmodule
