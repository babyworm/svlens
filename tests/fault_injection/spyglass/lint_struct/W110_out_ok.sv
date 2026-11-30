module subw(input logic [7:0] d, output logic [7:0] q);
  assign q = d;
endmodule
module t_w110o(input logic [7:0] a, output logic [15:0] y);
  logic [7:0] q;
  subw u(.d(a), .q(q));
  assign y = {8'h00, q};
endmodule
