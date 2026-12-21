module top(input logic ca,cb,input logic [2:5] p,m,output logic [2:5] left,right);
logic [2:5] a,b;
always_ff @(posedge ca) begin a<=p; left<=a; end
always_ff @(posedge cb) begin b<=p; right<=b; end
endmodule
