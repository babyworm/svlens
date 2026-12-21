module sink(input logic tick, level, output logic q);
logic early,late;
always_ff @(posedge tick) begin early<=level; late<=early; end
assign q=early;
endmodule
module top(input logic ca,cb,p,output logic left,right);
logic x;
always_ff @(posedge ca) begin x<=p; left<=x; end
sink u(cb,p,right);
endmodule
