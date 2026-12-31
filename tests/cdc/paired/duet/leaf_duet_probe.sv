module pickup(input logic ck, kill, src, output logic level);
logic early;
always_ff @(posedge ck or posedge kill)
  if (kill) begin early <= '0; level <= '0; end
  else begin early <= src; level <= early; end
endmodule
module relay(input logic ck, kill, src, output logic out);
pickup cell_a(ck,kill,src,out);
endmodule
module top(input logic ca, cb, cc, kill, input logic mark, output logic far_o, local_o);
logic captured;
always_ff @(posedge cb or posedge kill)
  if (kill) begin captured <= '0; end
  else begin captured <= mark; end
relay east(ca,kill,captured,far_o);
always_ff @(posedge cc or posedge kill)
  if (kill) begin local_o <= '0; end
  else begin local_o <= captured; end
endmodule
