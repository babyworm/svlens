module sub(input logic clk, input logic a, output logic q);
  int errs;
  always_ff @(posedge clk) q <= a;
  initial errs = 0;
  always @(posedge clk) begin
    assert (q == a) else $error("mismatch");
  end
endmodule
module top(input logic clk, input logic a, output logic q);
  sub u_sub(.clk(clk), .a(a), .q(q));
endmodule
