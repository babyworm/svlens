module t_w528(input logic clk, input logic a, output logic y);
  logic dbg;
  always_ff @(posedge clk) begin
    dbg <= a;           // set but never read
    y   <= a;
  end
endmodule
