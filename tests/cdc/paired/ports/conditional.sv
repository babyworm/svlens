module top(input logic ca,cb,p,en, output logic left,right);
logic x,s,r;

always_ff @(posedge ca) begin x<=p; left<=x; end
always_ff @(posedge cb) begin if(en) s<=p; r<=s; end
assign right=r;
endmodule
