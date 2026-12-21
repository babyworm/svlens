module top(input logic ca,cb,input logic [4:1] p,m,output logic [4:1] left,right);
logic [4:1] a,b;
always_ff @(posedge ca) begin a<=p; left<=a; end
always_ff @(posedge cb) begin b<=p; right<={b[3:1],b[4]}; end
endmodule
