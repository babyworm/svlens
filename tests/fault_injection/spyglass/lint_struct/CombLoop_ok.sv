module t_comb(input logic clk, input logic a, input logic b, output logic y);
  logic p, q, qr;
  assign p = a & qr;
  assign q = b | p;
  always_ff @(posedge clk) qr <= q;   // loop broken by a flop
  assign y = q;
endmodule
