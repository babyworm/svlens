module top(input logic ca,cb,p,en, output logic left,right);
logic x,s,r;
wire pad=p ^ en;
always_ff @(posedge ca) begin x<=p; left<=x; end
always_ff @(posedge cb) begin s<=pad; r<=s; end
assign right=r;
endmodule
