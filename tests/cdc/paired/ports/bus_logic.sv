module top(input logic ca,cb,input logic [3:0] p,m,output logic [3:0] left,right);
logic [3:0] a,b;
always_ff @(posedge ca) begin a<=p; left<=a; end
always_ff @(posedge cb) begin b<=p; right<=b ^ m; end
endmodule
