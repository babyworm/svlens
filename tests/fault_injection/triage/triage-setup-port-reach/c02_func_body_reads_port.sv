module top(input logic clk, rst_n, d, output logic q);
  function automatic logic get(); return d; endfunction
  logic m;
  always_comb m = get();
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q <= 0; else q <= m;
endmodule
